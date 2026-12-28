#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// ─────────────────────────────────────────────────────────────────────────────

enum class PathType : uint8_t
{
    Local,   // C:/foo/bar  or  /usr/local/bin
    UNC,     // //server/share/dir
    HTTP,    // http://example.com/path
    HTTPS,   // https://example.com/path
};

// ─────────────────────────────────────────────────────────────────────────────
/// Unified, purely lexical path abstraction covering local filesystem paths,
/// UNC network paths, and HTTP/HTTPS URLs under a single interface.
///
/// Paths are stored internally in normalized form using forward slashes with
/// lowercase scheme/host for URLs.  The type is detected once at construction.
/// All instances are immutable after construction.
///
/// This class never inspects the filesystem or the network - every member is a
/// string operation on the stored name.  For on-disk questions (existence,
/// directory-vs-file, permissions, enumeration) convert via ToFSPath() and use
/// FileHelpers.
// ─────────────────────────────────────────────────────────────────────────────

class ZPath
{
public:
    //-------------------------------------------------------------------------
    // Construction
    //-------------------------------------------------------------------------

    ZPath() = default;
    ZPath(const char*                   path);
    ZPath(const std::string&            path);
    ZPath(const std::wstring&           path);      // stored internally as wide string
    ZPath(const std::filesystem::path&  path);      // always treated as Local or UNC
    ZPath(PathType type, std::string_view path);    // explicit type - skips detection
    ZPath(PathType type, std::wstring_view path);   // explicit type - skips detection

    ZPath(const ZPath&)            = default;
    ZPath(ZPath&&)                 = default;
    ZPath& operator=(const ZPath&) = default;
    ZPath& operator=(ZPath&&)      = default;

    //-------------------------------------------------------------------------
    // Classification - purely lexical, never touches disk or network
    //-------------------------------------------------------------------------

    PathType Type()     const noexcept { return m_type; }
    bool IsLocal()      const noexcept { return m_type == PathType::Local; }
    bool IsUNC()        const noexcept { return m_type == PathType::UNC; }
    bool IsHTTP()       const noexcept { return m_type == PathType::HTTP || m_type == PathType::HTTPS; }
    bool IsRemote()     const noexcept { return IsUNC() || IsHTTP(); }
    bool IsAbsolute()   const noexcept;
    bool IsRelative()   const noexcept { return !IsAbsolute(); }
    bool IsEmpty()      const noexcept { return m_path.empty(); }
    bool IsRoot()       const noexcept { return !m_path.empty() && m_path.size() == RootLength(); }

    //-------------------------------------------------------------------------
    // Decomposition - all string-based, no disk access
    //
    // Filename/Stem/Segments/ToNativeString are thin aliases that resolve to the
    // A or W flavor for the build's character width; call those directly when you
    // need a specific width regardless of _UNICODE.  Extension has no alias - use
    // ExtensionA/ExtensionW.
    //-------------------------------------------------------------------------

#ifdef _UNICODE
    std::wstring                Filename()          const;
    std::wstring                Stem()              const;
    std::vector<std::wstring>   Segments()          const;
    std::wstring                ToNativeString()    const;
#else
    std::string                 Filename()          const;
    std::string                 Stem()              const;
    std::vector<std::string>    Segments()          const;
    std::string                 ToNativeString()    const;
#endif

    std::string                 FilenameA()     const;  // last path segment
    std::string                 StemA()         const;  // Filename() without extension
    std::string                 ExtensionA()    const;  // includes dot, e.g. ".cpp"
    std::vector<std::string>    SegmentsA()     const;  // path components, excludes root

    std::wstring                FilenameW()     const;  // last path segment
    std::wstring                StemW()         const;  // Filename() without extension
    std::wstring                ExtensionW()    const;  // includes dot, e.g. ".cpp"
    std::vector<std::wstring>   SegmentsW()     const;  // path components, excludes root

    ZPath                       Parent()            const;  // everything before the last segment
    ZPath                       Root()              const;  // scheme+host, drive root, or UNC root

    // URL-only - returns empty string for non-HTTP paths or if the component is absent.
    std::string Query()    const;  // text after '?' and before '#'
    std::string Fragment() const;  // text after '#'

    // URL userinfo (credentials).  When a URL is given as
    // "scheme://user:password@host/path" the credentials are parsed out of the
    // authority at construction and stored separately: they are NOT part of the
    // canonical path, so ToString(), Root(), comparison and hashing all ignore
    // them (credentials never leak into logs or session keys).  All return empty
    // for non-HTTP paths or when the component is absent.  Derived paths (Parent,
    // Root, Append, ...) do not carry credentials.
    bool        HasCredentials() const noexcept { return !m_user.empty() || !m_password.empty(); }
    std::string Username()       const;  // userinfo before the first ':'
    std::string Password()       const;  // userinfo after the first ':'
    std::string Host()           const;  // authority host[:port], credentials excluded

    //-------------------------------------------------------------------------
    // Relative path operations - return new instances, never mutate
    //-------------------------------------------------------------------------

    ZPath RelativeTo(const ZPath& base) const;  // empty if the types or roots are incompatible
    ZPath Append(std::string  segment) const;
    ZPath Append(std::wstring segment) const;
    ZPath operator/(std::string  segment) const { return Append(std::move(segment)); }
    ZPath operator/(std::wstring segment) const { return Append(std::move(segment)); }

    //-------------------------------------------------------------------------
    // Normalization
    //-------------------------------------------------------------------------

    // Textual only: resolves '.' and '..' without any disk access. Already applied at construction, so this
    // is a copy.
    ZPath Normalized() const;

    //-------------------------------------------------------------------------
    // Conversion
    //-------------------------------------------------------------------------

    std::string           ToString()        const;
    std::wstring          ToWString()       const;
    std::string           ToNativeStringA() const;
    std::wstring          ToNativeStringW() const;          // backslashes on Windows

    // Like ToString() but re-embeds "user:password@" userinfo for URLs that carry
    // credentials.  Use only where credentials must travel with the URL (e.g. a
    // curl request target); prefer ToString() everywhere else so credentials stay
    // out of logs and session keys.  Identical to ToString() when there are none.
    std::string           ToStringWithCredentials() const;

    // Pure lexical conversion - does not touch disk.  Empty for HTTP/HTTPS, which
    // have no filesystem equivalent.
    std::filesystem::path ToFSPath()        const;

    //-------------------------------------------------------------------------
    // Comparison
    //-------------------------------------------------------------------------

    bool operator==(const ZPath& rhs) const noexcept;
    bool operator!=(const ZPath& rhs) const noexcept { return !(*this == rhs); }
    bool operator< (const ZPath& rhs) const noexcept;

    // True if this path lies strictly beneath `ancestor` at any depth.  Purely
    // lexical (no disk access): the path types and roots must match, and segments
    // are compared with the same case rules as operator== (case-insensitive for
    // Windows-local and UNC).  Query/fragment are ignored for URLs.  A path is
    // never a child of itself, of an empty path, or of a differently-typed path.
    bool IsChildOf(const ZPath& ancestor) const noexcept;

private:

    //--- parsing & normalization ---------------------------------------------

    static PathType     DetectType(std::wstring_view path) noexcept;
    static std::wstring NormalizePath(std::wstring_view input, PathType type);
    static std::wstring ResolveDots(std::wstring_view segments, bool isAbsolute);

    // Pulls "user:password@" out of the authority of an HTTP(S) m_path into
    // m_user/m_password and strips it from m_path.  Called once at construction.
    void                ExtractCredentials();

    //--- structural offsets into m_path --------------------------------------

    size_t RootLength()    const noexcept; // chars in root prefix (excl. trailing '/' for URLs/UNC)
    size_t SegmentStart()  const noexcept; // index of first char in first path segment
    size_t QueryStart()    const noexcept; // index of '?' or npos
    size_t FragmentStart() const noexcept; // index of '#' or npos

    std::wstring_view PathPart() const noexcept; // m_path stripped of query and fragment

    //--- comparison helpers --------------------------------------------------

    static bool         LocalPathsCaseSensitive() noexcept;
    static std::wstring CompareKey(std::wstring s, PathType type);

    //--- data ----------------------------------------------------------------

    std::wstring    m_path; // normalized, forward slashes; credential-free for URLs
    PathType        m_type = PathType::Local;

    // URL userinfo, split out of m_path at construction (see ExtractCredentials).
    std::wstring    m_user;
    std::wstring    m_password;

    friend struct std::hash<ZPath>;
};


#ifdef _UNICODE
    inline std::wstring                 ZPath::Filename()       const { return FilenameW(); }
    inline std::wstring                 ZPath::Stem()           const { return StemW(); }
    inline std::vector<std::wstring>    ZPath::Segments()       const { return SegmentsW(); }
    inline std::wstring                 ZPath::ToNativeString() const { return ToNativeStringW(); }
#else
    inline std::string                  ZPath::Filename()       const { return FilenameA(); }
    inline std::string                  ZPath::Stem()           const { return StemA(); }
    inline std::vector<std::string>     ZPath::Segments()       const { return SegmentsA(); }
    inline std::string                  ZPath::ToNativeString() const { return ToNativeStringA(); }
#endif


// ─────────────────────────────────────────────────────────────────────────────
// std::hash specialization - allows ZPath in unordered_map / unordered_set
// ─────────────────────────────────────────────────────────────────────────────

template<>
struct std::hash<ZPath>
{
    size_t operator()(const ZPath& path) const noexcept;
};
