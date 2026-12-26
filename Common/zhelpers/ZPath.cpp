#include "ZPath.h"

#include <algorithm>
#include "StringHelpers.h"

namespace
{
    // Drive-letter handling is ASCII-only. Passing a wchar_t to the narrow <cctype> functions is undefined
    // behavior for values outside unsigned char, so the ASCII range is tested directly.
    inline bool IsAsciiAlpha(wchar_t c) noexcept
    {
        return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
    }

    inline wchar_t ToAsciiUpper(wchar_t c) noexcept
    {
        return (c >= L'a' && c <= L'z') ? static_cast<wchar_t>(c - L'a' + L'A') : c;
    }

    // Lowercases the host portion of a URL authority while preserving the case of
    // any "user:password@" userinfo prefix (credentials are case-sensitive).
    std::wstring NormalizeAuthorityCase(const std::wstring& authority)
    {
        size_t at = authority.rfind(L'@');  // userinfo ends at the last '@'
        if (at == std::wstring::npos)
            return SH::to_lower(authority);
        return authority.substr(0, at + 1) + SH::to_lower(authority.substr(at + 1));
    }

    // An authority ends where the path, query or fragment begins.  Ending it only at
    // '/' would read "https://host?u=a@evil.com" as a login to evil.com.
    size_t AuthorityEnd(std::wstring_view url, size_t authorityStart) noexcept
    {
        size_t end = url.find_first_of(L"/?#", authorityStart);
        return end == std::wstring_view::npos ? url.size() : end;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Type detection
// ─────────────────────────────────────────────────────────────────────────────

PathType ZPath::DetectType(std::wstring_view path) noexcept
{
    // Schemes are case-insensitive.
    if (SH::StartsWith(path, L"https://", false)) return PathType::HTTPS;
    if (SH::StartsWith(path, L"http://",  false)) return PathType::HTTP;
    if (path.size() >= 2 && (path.substr(0, 2) == L"//" || path.substr(0, 2) == L"\\\\"))
        return PathType::UNC;
    return PathType::Local;
}

// ─────────────────────────────────────────────────────────────────────────────
// Dot resolution
//
// Takes a path fragment with NO leading slash (and no scheme/query/fragment).
// isAbsolute: in an absolute context, '..' that would exceed the root is
// silently dropped.
// ─────────────────────────────────────────────────────────────────────────────

std::wstring ZPath::ResolveDots(std::wstring_view path, bool isAbsolute)
{
    std::vector<std::wstring_view> stack;
    size_t i = 0;

    while (i <= path.size())
    {
        size_t next = path.find('/', i);
        if (next == std::wstring_view::npos) next = path.size();

        std::wstring_view seg = path.substr(i, next - i);
        i = next + 1;

        if (seg.empty() || seg == L".")
            continue;

        if (seg == L"..")
        {
            if (!stack.empty() && stack.back() != L"..")
                stack.pop_back();
            else if (!isAbsolute)
                stack.push_back(seg);  // can't resolve without knowing base - keep it
            // if absolute and stack is empty we can't go above root - drop it
        }
        else
        {
            stack.push_back(seg);
        }
    }

    std::wstring result;
    result.reserve(path.size());
    for (size_t j = 0; j < stack.size(); ++j)
    {
        if (j > 0) result += L'/';
        result += stack[j];
    }
    return result;
}

// ─────────────────────────────────────────────────────────────────────────────
// Normalization
//
// Canonical form:
//   - forward slashes
//   - lowercase scheme and host for URLs
//   - no trailing slash (except bare drive roots like "C:/")
//   - '.' and '..' resolved textually ("a/.." normalizes to ".", never to an empty path)
// ─────────────────────────────────────────────────────────────────────────────

std::wstring ZPath::NormalizePath(std::wstring_view input, PathType type)
{
    if (input.empty()) return {};

    std::wstring s(input);
    size_t slashEnd = s.size();
    if (type == PathType::HTTP || type == PathType::HTTPS)
        slashEnd = std::min<size_t>(s.find_first_of(L"?#"), s.size());     // a query or fragment is left as written
    std::replace(s.begin(), s.begin() + (std::ptrdiff_t)slashEnd, L'\\', L'/');

    // ── HTTP / HTTPS ─────────────────────────────────────────────────────────

    if (type == PathType::HTTP || type == PathType::HTTPS)
    {
        size_t schemeEnd = s.find(L"://");
        if (schemeEnd == std::wstring::npos)
            return s;  // malformed - return as-is

        std::wstring scheme(SH::to_lower(s.substr(0, schemeEnd)));
        size_t authorityStart = schemeEnd + 3;
        size_t authorityEnd   = AuthorityEnd(s, authorityStart);

        std::wstring authority   = NormalizeAuthorityCase(s.substr(authorityStart, authorityEnd - authorityStart));
        std::wstring pathAndRest = s.substr(authorityEnd);  // keeps the leading '/', '?' or '#'

        // Separate path from query + fragment
        std::wstring urlPath;
        std::wstring queryAndFragment;
        size_t qOrHash = pathAndRest.find_first_of(L"?#");
        if (qOrHash == std::wstring::npos)
        {
            urlPath          = pathAndRest;
            queryAndFragment.clear();
        }
        else
        {
            urlPath          = pathAndRest.substr(0, qOrHash);
            queryAndFragment = pathAndRest.substr(qOrHash);
        }

        // Resolve dots in the path portion (skip the leading '/')
        std::wstring resolvedPath;
        if (!urlPath.empty())
        {
            std::wstring dots = ResolveDots(std::wstring_view(urlPath).substr(1), /*isAbsolute=*/true);
            resolvedPath = L"/" + dots;
        }

        // Strip trailing slash unless the path is exactly "/"
        if (resolvedPath.size() > 1 && resolvedPath.back() == L'/')
            resolvedPath.pop_back();

        return scheme + L"://" + authority + resolvedPath + queryAndFragment;
    }

    // ── UNC ──────────────────────────────────────────────────────────────────

    if (type == PathType::UNC)
    {
        // "//server/share/rest..."
        std::wstring_view body(s);
        body = body.substr(2);  // skip leading "//"

        size_t serverEnd = body.find(L'/');
        if (serverEnd == std::wstring::npos)
            return L"//" + std::wstring(body);  // bare "//server"

        std::wstring      server      = std::wstring(body.substr(0, serverEnd));
        std::wstring_view afterServer = body.substr(serverEnd + 1);

        size_t shareEnd = afterServer.find(L'/');
        if (shareEnd == std::wstring::npos)
            return L"//" + server + L"/" + std::wstring(afterServer);  // "//server/share"

        std::wstring      share      = std::wstring(afterServer.substr(0, shareEnd));
        std::wstring_view afterShare = afterServer.substr(shareEnd + 1);

        std::wstring pathPart = ResolveDots(afterShare, /*isAbsolute=*/true);

        std::wstring result = L"//" + server + L"/" + share;
        if (!pathPart.empty())
            result += L"/" + pathPart;
        return result;
    }

    // ── Local ──────────────────────────────────────────────────────────────────

    std::wstring      root;
    std::wstring_view rest;
    bool              isAbsolute = true;

    if (s.size() >= 2 && IsAsciiAlpha(s[0]) && s[1] == L':')
    {
        wchar_t driveLetter = ToAsciiUpper(s[0]);

        if (s.size() > 2 && s[2] != L'/')
        {
            // Drive-relative: "C:foo" means "foo relative to the current directory on drive C", not
            // "C:/foo", so no '/' is injected.
            root = { driveLetter, L':' };
            rest = std::wstring_view(s).substr(2);
            isAbsolute = false;
        }
        else
        {
            // Windows drive: normalize to "X:/" form
            root = { driveLetter, L':', L'/' };
            rest = std::wstring_view(s).substr(s.size() >= 3 && s[2] == L'/' ? 3 : 2);
        }
    }
    else if (!s.empty() && s[0] == '/')
    {
        root = L"/";
        rest = std::wstring_view(s).substr(1);
    }
    else
    {
        root.clear();
        rest = s;
        isAbsolute = false;
    }

    std::wstring resolved = ResolveDots(rest, isAbsolute);

    // "." or "a/.." cancels down to nothing, but it still names a place: the current directory.
    // Say so, because an empty result is how this function reports that it was given no path.
    if (root.empty() && resolved.empty())
        return L".";

    if (root.empty())
        return resolved;

    if (resolved.empty())
        return isAbsolute ? root : root + L".";  // bare "C:/" or "/"; a bare "C:" would read back as "C:/"

    return root + resolved;
}

// ─────────────────────────────────────────────────────────────────────────────
// Credential extraction
//
// Splits any "user:password@" userinfo out of an HTTP(S) authority into
// m_user/m_password and removes it from m_path, so the stored path stays
// credential-free.  NormalizePath has already preserved the userinfo's case, so
// this runs on the normalized path.  A no-op for non-URL paths.
// ─────────────────────────────────────────────────────────────────────────────

void ZPath::ExtractCredentials()
{
    m_user.clear();
    m_password.clear();

    if (!IsHTTP()) return;

    size_t schemeEnd = m_path.find(L"://");
    if (schemeEnd == std::wstring::npos) return;

    size_t authStart = schemeEnd + 3;
    size_t authEnd   = AuthorityEnd(m_path, authStart);

    // The userinfo, if present, ends at the last '@' inside the authority.
    size_t at = m_path.rfind(L'@', authEnd == 0 ? 0 : authEnd - 1);
    if (at == std::wstring::npos || at < authStart)
        return;

    std::wstring userinfo = m_path.substr(authStart, at - authStart);
    m_path.erase(authStart, at - authStart + 1);  // remove "userinfo@"

    size_t colon = userinfo.find(L':');
    if (colon == std::wstring::npos)
    {
        m_user = userinfo;
    }
    else
    {
        m_user     = userinfo.substr(0, colon);
        m_password = userinfo.substr(colon + 1);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Constructors
// ─────────────────────────────────────────────────────────────────────────────

ZPath::ZPath(const char* _path)
{
    std::wstring path(SH::s2w(std::string(_path)));

    m_type = DetectType(path);
    m_path = NormalizePath(path, m_type);
    ExtractCredentials();
}

ZPath::ZPath(const std::string& _path)
    : ZPath(SH::s2w(_path))
{
}

ZPath::ZPath(const std::wstring& _path)
{
    std::wstring path(_path);
    m_type = DetectType(path);
    m_path = NormalizePath(path, m_type);
    ExtractCredentials();
}

ZPath::ZPath(const std::filesystem::path& path)
    : ZPath(path.generic_wstring())
{
}

ZPath::ZPath(PathType type, std::string_view path)
    : m_path(NormalizePath(SH::s2w(std::string(path)), type))
    , m_type(type)
{
    ExtractCredentials();
}

ZPath::ZPath(PathType type, std::wstring_view path)
    : m_path(NormalizePath(path, type))
    , m_type(type)
{
    ExtractCredentials();
}

// ─────────────────────────────────────────────────────────────────────────────
// Structural offsets
// ─────────────────────────────────────────────────────────────────────────────

// Returns the number of characters in the "root" prefix.  For drive
// paths ("C:/") the root includes the trailing slash; for URLs and UNC the
// trailing slash before the first path segment is NOT part of the root length.
//
//   "C:/foo"             → 3   (root = "C:/")
//   "/usr/local"         → 1   (root = "/")
//   "//server/share/dir" → 14  (root = "//server/share")
//   "https://host/path"  → 11  (root = "https://host")
//   "relative/path"      → 0   (no root)

size_t ZPath::RootLength() const noexcept
{
    if (m_path.empty()) return 0;

    if (IsHTTP())
    {
        size_t schemeEnd = m_path.find(L"://");
        if (schemeEnd == std::wstring::npos) return 0;
        return AuthorityEnd(m_path, schemeEnd + 3);
    }

    if (IsUNC())
    {
        // Skip "//" then find end of server, then end of share
        size_t pos = 2;
        pos = m_path.find(L'/', pos);
        if (pos == std::wstring::npos) return m_path.size();
        pos = m_path.find(L'/', pos + 1);
        return (pos == std::wstring::npos) ? m_path.size() : pos;
    }

    // Local
    if (m_path.size() >= 3
        && IsAsciiAlpha(m_path[0])
        && m_path[1] == L':'
        && m_path[2] == L'/')
        return 3;  // "C:/"

    if (!m_path.empty() && m_path[0] == L'/')
        return 1;  // Unix "/"

    return 0;  // relative
}

// Returns the index of the first character in the first path segment, i.e.
// just past the root and its trailing separator (if any).
size_t ZPath::SegmentStart() const noexcept
{
    size_t root = RootLength();
    // For C:/ root already includes the slash; for URLs/UNC the slash is at [root]
    if (root < m_path.size() && m_path[root] == L'/')
        return root + 1;
    return root;
}

size_t ZPath::QueryStart() const noexcept
{
    if (!IsHTTP()) return std::wstring::npos;
    size_t pos = m_path.find_first_of(L"?#");     // a '?' after the '#' is part of the fragment
    return (pos != std::wstring::npos && m_path[pos] == L'?') ? pos : std::wstring::npos;
}

size_t ZPath::FragmentStart() const noexcept
{
    if (!IsHTTP()) return std::wstring::npos;
    return m_path.find(L'#');
}

// Returns a view of m_path with any query string and fragment stripped.
std::wstring_view ZPath::PathPart() const noexcept
{
    if (!IsHTTP()) return m_path;

    size_t end = m_path.size();
    size_t qs = QueryStart();
    if (qs != std::wstring::npos) end = std::min<size_t>(end, qs);
    size_t fs = FragmentStart();
    if (fs != std::wstring::npos) end = std::min<size_t>(end, fs);
    return std::wstring_view(m_path).substr(0, end);
}

// ─────────────────────────────────────────────────────────────────────────────
// Classification
// ─────────────────────────────────────────────────────────────────────────────

bool ZPath::IsAbsolute() const noexcept
{
    return RootLength() > 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// Decomposition
// ─────────────────────────────────────────────────────────────────────────────

std::string ZPath::FilenameA() const
{
    return SH::w2s(FilenameW());
}

std::wstring ZPath::FilenameW() const
{
    std::wstring_view p = PathPart();
    size_t slash = p.rfind(L'/');
    if (slash == std::wstring_view::npos)
        return std::wstring(p);
    return std::wstring(p.substr(slash + 1));
}

std::string ZPath::StemA() const
{
    return SH::w2s(StemW());
}

std::wstring ZPath::StemW() const
{
    std::wstring fn = FilenameW();
    size_t dot = fn.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0) return fn;
    return fn.substr(0, dot);
}

std::string ZPath::ExtensionA() const
{
    return SH::w2s(ExtensionW());
}

std::wstring ZPath::ExtensionW() const
{
    std::wstring fn = FilenameW();
    size_t dot = fn.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0) return {};
    return fn.substr(dot);
}

// Returns the parent path.  Query strings and fragments are dropped in the
// result - the parent of a URL path never carries them.
ZPath ZPath::Parent() const
{
    if (m_path.empty()) return {};

    std::wstring_view p = PathPart();
    size_t slash = p.rfind(L'/');

    // If the last slash is within (or before) the root, there's nothing higher
    if (slash == std::wstring::npos || slash < SegmentStart())
        return Root();

    return ZPath(m_type, std::wstring(p.substr(0, slash)));
}

// Returns the root of this path:
//   Local  "C:/foo/bar"           → "C:/"
//   Local  "/usr/local"           → "/"
//   UNC    "//server/share/dir"   → "//server/share"
//   HTTPS  "https://host/a/b"     → "https://host"
ZPath ZPath::Root() const
{
    if (m_path.empty()) return {};
    size_t len = RootLength();
    if (len == 0) return {};
    return ZPath(m_type, m_path.substr(0, len));
}

// Returns path segments beyond the root (query/fragment excluded).
//   "C:/Projects/src/main.cpp"     → {"Projects", "src", "main.cpp"}
//   "https://host/api/data.json"   → {"api", "data.json"}

std::vector<std::string> ZPath::SegmentsA() const
{
    return SH::w2s(SegmentsW());
}

std::vector<std::wstring> ZPath::SegmentsW() const
{
    std::wstring_view p = PathPart();
    size_t start = SegmentStart();
    if (start >= p.size()) return {};

    std::vector<std::wstring> result;
    std::wstring_view rest = p.substr(start);
    size_t i = 0;

    while (i <= rest.size())
    {
        size_t next = rest.find(L'/', i);
        if (next == std::wstring_view::npos) next = rest.size();
        if (next > i)
            result.emplace_back(rest.substr(i, next - i));
        i = next + 1;
    }
    return result;
}

std::string ZPath::Query() const
{
    if (!IsHTTP()) return {};
    size_t qs = QueryStart();
    if (qs == std::wstring::npos) return {};
    size_t fs = m_path.find(L'#', qs);
    size_t end = (fs != std::wstring::npos) ? fs : m_path.size();
    return SH::w2s(m_path.substr(qs + 1, end - qs - 1));
}

std::string ZPath::Fragment() const
{
    if (!IsHTTP()) return {};
    size_t fs = FragmentStart();
    if (fs == std::wstring::npos) return {};
    return SH::w2s(m_path.substr(fs + 1));
}

std::string ZPath::Username() const
{
    return SH::w2s(m_user);
}

std::string ZPath::Password() const
{
    return SH::w2s(m_password);
}

// Re-embeds credentials into the URL string.  Yields
// "scheme://user:password@host/path"; the password (and its ':') is omitted when
// only a username is present.  Falls back to ToString() when there are no
// credentials or the path is not an HTTP(S) URL.
std::string ZPath::ToStringWithCredentials() const
{
    if (!HasCredentials() || !IsHTTP())
        return ToString();

    size_t schemeEnd = m_path.find(L"://");
    if (schemeEnd == std::wstring::npos)
        return ToString();

    std::wstring userinfo = m_user;
    if (!m_password.empty())
        userinfo += L':' + m_password;

    size_t authStart = schemeEnd + 3;
    return SH::w2s(m_path.substr(0, authStart) + userinfo + L'@' + m_path.substr(authStart));
}

// Returns the authority host[:port] for URLs, with any credentials excluded
// (credentials are never stored in m_path).  Empty for non-HTTP paths.
std::string ZPath::Host() const
{
    if (!IsHTTP()) return {};

    size_t schemeEnd = m_path.find(L"://");
    if (schemeEnd == std::wstring::npos) return {};

    size_t start = schemeEnd + 3;

    return SH::w2s(m_path.substr(start, AuthorityEnd(m_path, start) - start));
}

// ─────────────────────────────────────────────────────────────────────────────
// Relative path operations
// ─────────────────────────────────────────────────────────────────────────────

// Returns the relative path from `base` to `this`, computed purely textually
// (no disk access) for every path type.  Segment comparison honors the same
// case rules as operator== (case-insensitive for Windows-local and UNC).
//
// Returns an empty path if the path types or roots are incompatible, since no
// sequence of segments can walk between them.  A successful result is never
// empty - when the two paths refer to the same location the result is ".".
ZPath ZPath::RelativeTo(const ZPath& base) const
{
    if (m_type != base.m_type)
        return {};

    if (Root() != base.Root())
        return {};

    const std::vector<std::wstring> thisSegs = SegmentsW();
    const std::vector<std::wstring> baseSegs = base.SegmentsW();

    auto segEqual = [this](const std::wstring& a, const std::wstring& b)
    {
        return CompareKey(a, m_type) == CompareKey(b, m_type);
    };

    size_t common = 0;
    const size_t minLen = std::min<size_t>(thisSegs.size(), baseSegs.size());
    while (common < minLen && segEqual(thisSegs[common], baseSegs[common]))
        ++common;

    std::wstring result;
    for (size_t i = common; i < baseSegs.size(); ++i)
    {
        if (!result.empty()) result += L'/';
        result += L"..";
    }
    for (size_t i = common; i < thisSegs.size(); ++i)
    {
        if (!result.empty()) result += L'/';
        result += thisSegs[i];
    }
    if (result.empty())
        result = L".";

    // The result is always a relative path.
    return ZPath(PathType::Local, result);
}

// Appends a path segment, returning a new ZPath.  Query and fragment are
// stripped from URL bases before appending.

ZPath ZPath::Append(std::string segment) const
{
    return Append(SH::s2w(segment));
}

ZPath ZPath::Append(std::wstring segment) const
{
    if (m_path.empty())
        return ZPath(segment);

    std::wstring base(PathPart());

    // Ensure exactly one separator between base and segment
    if (!base.empty() && base.back() == L'/')
        base.pop_back();

    size_t start = segment.find_first_not_of(L'/');
    if (start == std::wstring::npos)
        return *this;
    if (start > 0)
        segment.erase(0, start);

    return ZPath(m_type, base + L'/' + segment);
}

// ─────────────────────────────────────────────────────────────────────────────
// Normalization
// ─────────────────────────────────────────────────────────────────────────────

ZPath ZPath::Normalized() const
{
    // Normalization is applied at construction, so this is a clean copy
    return *this;
}

// ─────────────────────────────────────────────────────────────────────────────
// Conversion
// ─────────────────────────────────────────────────────────────────────────────

std::string ZPath::ToString() const
{
    return SH::w2s(m_path);
}

std::wstring ZPath::ToWString() const
{
    return m_path;
}

// Returns the path using the OS-native separator (backslash on Windows).
// Works for all path types - useful when passing local/UNC paths to Win32 APIs.
std::string ZPath::ToNativeStringA() const
{
    return SH::w2s(ToNativeStringW());
}

std::wstring ZPath::ToNativeStringW() const
{
#ifdef _WIN32
    std::wstring result = m_path;
    std::replace(result.begin(), result.end(), L'/', L'\\');
    return result;
#else
    return m_path;
#endif
}

// HTTP/HTTPS paths have no filesystem equivalent, so they yield an empty path. Callers that hand the result
// to <filesystem> then get a clean failure instead of operating on a nonsense name; check IsHTTP() first
// where the distinction matters.
std::filesystem::path ZPath::ToFSPath() const
{
    if (IsHTTP())
        return {};

    return std::filesystem::path(m_path);
}

// ─────────────────────────────────────────────────────────────────────────────
// Comparison
// ─────────────────────────────────────────────────────────────────────────────

bool ZPath::LocalPathsCaseSensitive() noexcept
{
#ifdef _WIN32
    return false;
#else
    return true;  // Linux; macOS is technically case-insensitive by default, but
                  // that's a filesystem property, so err on the strict side
#endif
}

// Produces the key used for comparison and hashing.
// - Local paths on Windows: lowercased
// - URL scheme+host: already lowercased during normalization, path is case-sensitive
// - UNC: treat case-insensitively (Windows convention)
std::wstring ZPath::CompareKey(std::wstring s, PathType type)
{
    if (type == PathType::Local && !LocalPathsCaseSensitive())
    {
        return SH::to_lower(s);
    }
    if (type == PathType::UNC)
    {
        return SH::to_lower(s);
    }
    return s;
}

bool ZPath::operator==(const ZPath& rhs) const noexcept
{
    if (m_type != rhs.m_type) return false;
    return CompareKey(m_path, m_type) == CompareKey(rhs.m_path, rhs.m_type);
}

bool ZPath::operator<(const ZPath& rhs) const noexcept
{
    if (m_type != rhs.m_type) return m_type < rhs.m_type;
    return CompareKey(m_path, m_type) < CompareKey(rhs.m_path, rhs.m_type);
}

// Returns true when this path is a strict descendant of `ancestor`.  The check is
// segment-wise so that "C:/foo" is NOT considered a parent of "C:/foobar".
bool ZPath::IsChildOf(const ZPath& ancestor) const noexcept
{
    if (m_type != ancestor.m_type)
        return false;

    if (IsEmpty() || ancestor.IsEmpty())
        return false;

    // Same tree only: drive/host/share (or the empty root of a relative path).
    if (Root() != ancestor.Root())
        return false;

    const std::vector<std::wstring> childSegs    = SegmentsW();
    const std::vector<std::wstring> ancestorSegs = ancestor.SegmentsW();

    // A child must have strictly more segments than the ancestor it descends from.
    if (childSegs.size() <= ancestorSegs.size())
        return false;

    for (size_t i = 0; i < ancestorSegs.size(); ++i)
    {
        if (CompareKey(childSegs[i], m_type) != CompareKey(ancestorSegs[i], m_type))
            return false;
    }

    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// std::hash
// ─────────────────────────────────────────────────────────────────────────────

size_t std::hash<ZPath>::operator()(const ZPath& path) const noexcept
{
    return std::hash<std::wstring>{}(ZPath::CompareKey(path.m_path, path.m_type));
}
