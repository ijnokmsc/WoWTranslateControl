using System;
using System.Linq;
using System.Net.Http;
using System.Reflection;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;

namespace WoWTranslateControl.Core;

/// <summary>
/// GitHub 更新检测：以仓库 Releases 的最新版为准，与本地程序集版本比较。
/// 网络失败一律静默当作「无更新」，绝不影响程序启动与正常使用。
/// </summary>
public sealed class UpdateChecker
{
    public const string RepoUrl = "https://github.com/ijnokmsc/WoWTranslateControl";
    public const string ReleasesUrl = RepoUrl + "/releases";
    private const string ApiLatest = "https://api.github.com/repos/ijnokmsc/WoWTranslateControl/releases/latest";

    public sealed record Result(bool HasUpdate, string LocalVersion, string LatestVersion, string ReleaseUrl)
    {
        public static readonly Result None = new(false, "", "", ReleasesUrl);
    }

    /// <summary>本地版本（去掉 +git hash），如 3.2.2。</summary>
    public static string LocalVersion()
    {
        var raw = Assembly.GetEntryAssembly()?.GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion
                  ?? Assembly.GetExecutingAssembly().GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion
                  ?? "0.0.0";
        var plus = raw.IndexOf('+');
        return plus > 0 ? raw[..plus] : raw;
    }

    /// <summary>
    /// 查最新 Release。normalizeTag 只做纯字符串处理，供测试直接验证版本比较；
    /// HTTP 部分用注入的 fetcher，测试可离线模拟。
    /// </summary>
    public static async Task<Result> CheckAsync(
        Func<string, CancellationToken, Task<string>>? fetcher = null,
        CancellationToken ct = default)
    {
        try
        {
            var local = LocalVersion();
            fetcher ??= DefaultFetcher;
            var json = await fetcher(ApiLatest, ct).ConfigureAwait(false);
            if (string.IsNullOrWhiteSpace(json)) return Result.None with { LocalVersion = local };

            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            var tag = root.TryGetProperty("tag_name", out var t) && t.ValueKind == JsonValueKind.String
                ? t.GetString() ?? "" : "";
            var url = root.TryGetProperty("html_url", out var u) && u.ValueKind == JsonValueKind.String
                ? u.GetString() ?? "" : ReleasesUrl;
            var latest = NormalizeTag(tag);
            if (latest.Length == 0) return Result.None with { LocalVersion = local };

            var hasUpdate = CompareVersion(latest, local) > 0;
            return new Result(hasUpdate, local, latest, string.IsNullOrWhiteSpace(url) ? ReleasesUrl : url);
        }
        catch
        {
            // 网络不可用 / API 限流 / JSON 损坏：一律当无更新，保证启动不受影响
            return Result.None with { LocalVersion = LocalVersion() };
        }
    }

    /// <summary>v3.2.2 / 3.2.2 / release-3.2.2 → 3.2.2（只留 x.y.z 数字段）。</summary>
    public static string NormalizeTag(string tag)
    {
        if (string.IsNullOrWhiteSpace(tag)) return "";
        var s = tag.Trim();
        var firstDigit = -1;
        for (var i = 0; i < s.Length; i++)
            if (char.IsDigit(s[i])) { firstDigit = i; break; }
        if (firstDigit < 0) return "";
        var end = firstDigit;
        var dots = 0;
        while (end < s.Length && (char.IsDigit(s[end]) || s[end] == '.'))
        {
            if (s[end] == '.') dots++;
            end++;
        }
        var core = s[firstDigit..end].TrimEnd('.');
        return dots >= 2 ? core : "";
    }

    /// <summary>a > b 返回正数，相等 0，a &lt; b 返回负数。非数字段按 0 处理。</summary>
    public static int CompareVersion(string a, string b)
    {
        var pa = (a ?? "").Split('.');
        var pb = (b ?? "").Split('.');
        for (var i = 0; i < Math.Max(pa.Length, pb.Length); i++)
        {
            var na = i < pa.Length && int.TryParse(pa[i], out var x) ? x : 0;
            var nb = i < pb.Length && int.TryParse(pb[i], out var y) ? y : 0;
            if (na != nb) return na.CompareTo(nb);
        }
        return 0;
    }

    private static async Task<string> DefaultFetcher(string url, CancellationToken ct)
    {
        using var req = new HttpRequestMessage(HttpMethod.Get, url);
        req.Headers.UserAgent.ParseAdd("WoWTranslateControl-UpdateChecker");
        req.Headers.Accept.ParseAdd("application/vnd.github+json");
        using var resp = await ProxyServer.SharedHttp.SendAsync(req, 8, ct).ConfigureAwait(false);
        resp.EnsureSuccessStatusCode();
        return await resp.Content.ReadAsStringAsync(ct).ConfigureAwait(false);
    }
}
