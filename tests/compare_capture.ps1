param(
    [Parameter(Mandatory = $true)][string]$Reference,
    [Parameter(Mandatory = $true)][string]$Actual,
    # 允许的差异像素占比（编辑器 FPS 文本等 UI 噪声）。
    [double]$MaxDiffPercent = 0.5,
    # 单通道差在此范围内视为一致（压缩/舍入噪声）。
    [int]$ChannelTolerance = 8
)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.IO;

public static class PpmDiff
{
    private static byte[] ReadPpm(string path, out int width, out int height)
    {
        using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read))
        using (var reader = new BinaryReader(fs))
        {
            Func<bool> skipSpaceAndComments = () =>
            {
                for (;;)
                {
                    byte b = reader.ReadByte();
                    if (b == (byte)'#')
                    {
                        while (reader.ReadByte() != (byte)'\n') { }
                        continue;
                    }
                    if (!char.IsWhiteSpace((char)b)) { fs.Position--; return true; }
                }
            };
            Func<int> readInt = () =>
            {
                skipSpaceAndComments();
                int value = 0;
                while (fs.Position < fs.Length)
                {
                    byte b = reader.ReadByte();
                    if (b < (byte)'0' || b > (byte)'9') { break; }
                    value = value * 10 + (b - (byte)'0');
                }
                return value;
            };

            skipSpaceAndComments();
            if (reader.ReadByte() != (byte)'P' || reader.ReadByte() != (byte)'6')
            {
                throw new InvalidDataException("不是 P6 PPM: " + path);
            }
            width = readInt();
            height = readInt();
            int maxValue = readInt();
            if (maxValue != 255) { throw new InvalidDataException("仅支持 8 位 PPM"); }
            int size = width * height * 3;
            byte[] data = reader.ReadBytes(size);
            if (data.Length != size) { throw new InvalidDataException("PPM 数据不完整: " + path); }
            return data;
        }
    }

    public static string Compare(string reference, string actual, double maxDiffPercent, int tolerance)
    {
        int rw, rh, aw, ah;
        byte[] r = ReadPpm(reference, out rw, out rh);
        byte[] a = ReadPpm(actual, out aw, out ah);
        if (rw != aw || rh != ah)
        {
            return string.Format("FAIL 尺寸不同: {0}x{1} vs {2}x{3}", rw, rh, aw, ah);
        }
        long pixels = (long)rw * rh;
        long diffPixels = 0;
        long maxDelta = 0;
        for (long i = 0; i < pixels; ++i)
        {
            int baseIndex = (int)(i * 3);
            int delta = Math.Max(Math.Abs(r[baseIndex] - a[baseIndex]),
                        Math.Max(Math.Abs(r[baseIndex + 1] - a[baseIndex + 1]),
                                 Math.Abs(r[baseIndex + 2] - a[baseIndex + 2])));
            if (delta > tolerance) { diffPixels++; }
            if (delta > maxDelta) { maxDelta = delta; }
        }
        double percent = pixels == 0 ? 0.0 : diffPixels * 100.0 / pixels;
        string status = percent <= maxDiffPercent ? "PASS" : "FAIL";
        return string.Format("{0} {1}x{2} 差异像素 {3}/{4} ({5:F3}%) 超阈值占比上限 {6}% 最大通道差 {7}",
            status, rw, rh, diffPixels, pixels, percent, maxDiffPercent, maxDelta);
    }
}
'@

$result = [PpmDiff]::Compare((Resolve-Path $Reference).Path, (Resolve-Path $Actual).Path,
    $MaxDiffPercent, $ChannelTolerance)
Write-Output $result
if ($result -notlike 'PASS*') { exit 1 }
