using System;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;

namespace JkLicenseGen
{
    /// <summary>
    /// CAR-BMS / JK 显示板 v1.1 授权码算法。
    ///
    /// 来源：对 v1.1正式版.bin 逆向得到常量，再用**两组实机 (设备码, 授权码) 校验通过**：
    ///   2B1A-7526-368099 → 67RF-ZQN1-T77D
    ///   E918-3F3B-784528 → 213S-Z6NM-P4B5
    /// 详见仓库 analysis/v1.1授权码算法逆向.md
    ///
    /// 算法：
    ///   digest = HMAC-SHA256(key = "C3BMS-Core1366-DisplayKey",
    ///                        msg = "CAR-BMS-DISPLAY-V1|&lt;设备码&gt;|PERM")
    ///   授权码 = Crockford Base32(摘要位流的前 12 个 5-bit 组) → XXXX-XXXX-XXXX
    /// </summary>
    public static class LicenseAlgorithm
    {
        // ---- 固件里被混淆的常量（已还原） ----
        private const string HmacKey = "C3BMS-Core1366-DisplayKey";
        private const string SaltPrefix = "CAR-BMS-DISPLAY-V1";
        private const string SaltSuffix = "PERM";

        /// <summary>Crockford Base32 字母表（去掉了易混淆的 I / L / O / U）</summary>
        private const string B32 = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

        /// <summary>自检用的实机真值，别删</summary>
        public static readonly (string Dev, string Lic)[] KnownPairs =
        {
            ("2B1A-7526-368099", "67RF-ZQN1-T77D"),
            ("E918-3F3B-784528", "213S-Z6NM-P4B5"),
        };

        /// <summary>
        /// 设备码归一化：去掉空格/横线等分隔符、转大写，还原成 XXXX-XXXX-NNNNNN。
        /// 设备码格式来自固件 sprintf("%02X%02X-%02X%02X-%06lu")：
        /// 前 8 位是十六进制，后 6 位是十进制序号。
        /// </summary>
        public static string NormalizeDevCode(string input)
        {
            string raw = Regex.Replace(input ?? string.Empty, "[^0-9A-Fa-f]", string.Empty).ToUpperInvariant();
            if (raw.Length != 14)
                throw new FormatException($"设备码应为 8 位十六进制 + 6 位数字（如 2B1A-7526-368099），当前只有 {raw.Length} 个有效字符。");
            if (!Regex.IsMatch(raw, "^[0-9A-F]{8}[0-9]{6}$"))
                throw new FormatException("设备码格式不对：前 8 位应为 0-9/A-F，后 6 位应为数字。");
            return $"{raw.Substring(0, 4)}-{raw.Substring(4, 4)}-{raw.Substring(8, 6)}";
        }

        /// <summary>
        /// 从摘要的位流开头取 12 个 5-bit 组 → Crockford Base32。
        /// 完全照抄固件里 base32_encode()（0x4200fca8）的取位方式：
        ///     bit = 5*i; k = bit >> 3; off = bit &amp; 7
        ///     v   = (d[k] &lt;&lt; 16) | (d[k+1] &lt;&lt; 8) | d[k+2]
        ///     ch  = B32[(v >> (19 - off)) &amp; 31]
        /// </summary>
        private static string Base32FromDigest(byte[] d, int count = 12)
        {
            var sb = new StringBuilder(count);
            for (int i = 0; i < count; i++)
            {
                int bit = 5 * i;
                int k = bit >> 3;
                int off = bit & 7;
                int v = (d[k] << 16) | (d[k + 1] << 8) | d[k + 2];
                sb.Append(B32[(v >> (19 - off)) & 0x1F]);
            }
            return sb.ToString();
        }

        /// <summary>设备码 → 原始 12 位授权码（不含横线）</summary>
        public static string GenerateRaw(string devCodeNormalized)
        {
            string msg = $"{SaltPrefix}|{devCodeNormalized}|{SaltSuffix}";
            using (var hmac = new HMACSHA256(Encoding.UTF8.GetBytes(HmacKey)))
            {
                byte[] digest = hmac.ComputeHash(Encoding.UTF8.GetBytes(msg));
                return Base32FromDigest(digest);
            }
        }

        /// <summary>设备码（任意写法）→ 授权码（XXXX-XXXX-XXXX），并回传归一化后的设备码</summary>
        public static string Generate(string input, out string devCodeNormalized)
        {
            devCodeNormalized = NormalizeDevCode(input);
            string lic = GenerateRaw(devCodeNormalized);
            return $"{lic.Substring(0, 4)}-{lic.Substring(4, 4)}-{lic.Substring(8, 4)}";
        }

        /// <summary>用两组实机真值验证算法与常量是否正确</summary>
        public static bool SelfTest(out string detail)
        {
            var sb = new StringBuilder();
            bool ok = true;
            foreach (var p in KnownPairs)
            {
                string got = Generate(p.Dev, out string norm);
                bool good = got == p.Lic;
                ok &= good;
                sb.AppendLine($"{norm}  期望 {p.Lic}  实算 {got}  {(good ? "OK" : "FAIL")}");
            }
            detail = sb.ToString();
            return ok;
        }
    }
}
