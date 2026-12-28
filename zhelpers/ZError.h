// MIT License
// Copyright 2025-2026 Alex Zvenigorodsky
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files(the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions :
//
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

#pragma once

// std::error_code plumbing for the Z* libraries.
//
// Rule: store the most specific value you have, query with std::errc.
//
// Storing (in order of preference - only fall to the next when the previous can't express it):
//
//      mLastError.clear();                                             // success
//      mLastError = ZError::LastSystemError();                         // the OS reported it
//      mLastError = std::make_error_code(std::errc::invalid_argument); // a portable condition fits
//      mLastError = ZError::MakeHTTPError(nStatus);                    // an HTTP status
//      mLastError = ZError::eFile::Misaligned;                         // nothing standard fits
//
// Querying - works regardless of which subclass produced the error, because each category
// maps its values onto the portable conditions via default_error_condition():
//
//      if (ec)                                            // any failure
//      if (ec == std::errc::no_such_file_or_directory)    // HTTP 404, ERROR_FILE_NOT_FOUND, ENOENT
//      if (ec == std::errc::permission_denied)            // HTTP 403, ERROR_ACCESS_DENIED, EACCES
//      if (ec == std::errc::host_unreachable)             // curl: DNS failure, connect refused or timed out
//      if (ZError::IsHTTPError(ec)) nStatus = ec.value(); // recover the raw status
//      zout << ec.message();                              // human readable, localized on Win32

#include <string>
#include <system_error>

#ifdef _WIN64
    #pragma warning(push)
        #include <Windows.h>
    #pragma warning(pop)
#else
    #include <cerrno>
#endif

#ifdef ENABLE_HTTP
    #include "curl/curl.h"
    #include <string_view>
#endif

namespace ZError
{
    //////////////////////////////////////////////////////////////////////////////////////////
    // Z-specific conditions
    //
    // Only conditions with no std::errc equivalent live here; anything the OS reported belongs in
    // LastSystemError() so the native code and message survive.
    //
    // There is no None/Success member: success is a default-constructed std::error_code, and `ec ==
    // eFile::None` would compare false against one, since the categories differ. Use `if (!ec)` and
    // `ec.clear()`.

    enum class eFile
    {
        Misaligned  = 1,     // unbuffered I/O sector alignment requirement not met
        EndOfFile   = 2,
        Unknown     = 3           // failed, with no more specific cause available
    };

    const std::error_category& FileCategory() noexcept;

    // Named make_error_code and found by ADL on eFile, so std::error_code's converting
    // constructor picks it up: `mLastError = eFile::Misaligned;` needs no cast.
    inline std::error_code make_error_code(eFile e) noexcept
    {
        return std::error_code(static_cast<int>(e), FileCategory());
    }


#ifdef ENABLE_HTTP
    //////////////////////////////////////////////////////////////////////////////////////////
    // HTTP status domain
    const std::error_category& HTTPCategory() noexcept;

    // The standard wording for an HTTP status ("Not Found" for 404), or an empty view for a status this
    // table doesn't carry, for which the caller falls back to the bare number.
    inline std::string_view HTTPStatusText(int nStatus) noexcept
    {
        struct StatusText
        {
            int                 nStatus;
            std::string_view    sText;
        };

        static constexpr StatusText kStatusText[] =
        {
            { 100, "Continue" },                { 101, "Switching Protocols" },

            { 200, "OK" },                      { 201, "Created" },
            { 202, "Accepted" },                { 204, "No Content" },
            { 206, "Partial Content" },

            { 301, "Moved Permanently" },       { 302, "Found" },
            { 303, "See Other" },               { 304, "Not Modified" },
            { 307, "Temporary Redirect" },      { 308, "Permanent Redirect" },

            { 400, "Bad Request" },             { 401, "Unauthorized" },
            { 403, "Forbidden" },               { 404, "Not Found" },
            { 405, "Method Not Allowed" },      { 406, "Not Acceptable" },
            { 407, "Proxy Authentication Required" },
            { 408, "Request Timeout" },         { 409, "Conflict" },
            { 410, "Gone" },                    { 411, "Length Required" },
            { 412, "Precondition Failed" },     { 413, "Content Too Large" },
            { 414, "URI Too Long" },            { 415, "Unsupported Media Type" },
            { 416, "Range Not Satisfiable" },   { 417, "Expectation Failed" },
            { 421, "Misdirected Request" },     { 422, "Unprocessable Content" },
            { 423, "Locked" },                  { 426, "Upgrade Required" },
            { 428, "Precondition Required" },   { 429, "Too Many Requests" },
            { 431, "Request Header Fields Too Large" },
            { 451, "Unavailable For Legal Reasons" },

            { 500, "Internal Server Error" },   { 501, "Not Implemented" },
            { 502, "Bad Gateway" },             { 503, "Service Unavailable" },
            { 504, "Gateway Timeout" },         { 505, "HTTP Version Not Supported" },
            { 507, "Insufficient Storage" },    { 511, "Network Authentication Required" },
        };

        for (const StatusText& entry : kStatusText)
        {
            if (entry.nStatus == nStatus)
                return entry.sText;
        }

        return {};
    }

    // Wraps an HTTP status as an error_code.
    //
    // std::error_code is truthy iff value() != 0, so a raw 200 would make `if (ec)` report failure on
    // success. Anything below 400 becomes a default-constructed (success) code; >= 400 is retained in
    // value().
    inline std::error_code MakeHTTPError(int nStatus) noexcept
    {
        if (nStatus < 400)
            return std::error_code();

        return std::error_code(nStatus, HTTPCategory());
    }

    inline bool IsHTTPError(const std::error_code& ec) noexcept
    {
        return ec.category() == HTTPCategory();
    }

    //////////////////////////////////////////////////////////////////////////////////////////
    // CURL domain
    //
    const std::error_category& CurlCategory() noexcept;

    inline std::error_code MakeCurlError(CURLcode code) noexcept
    {
        if (code == CURLE_OK)
            return std::error_code();

        return std::error_code(static_cast<int>(code), CurlCategory());
    }

#endif

    //////////////////////////////////////////////////////////////////////////////////////////
    // Native OS domain
    //
    // A free function because a member named GetLastError() would shadow the Win32 ::GetLastError() inside
    // every member function, and `mnLastError = GetLastError();` would quietly compile to self-assignment.

    inline std::error_code LastSystemError() noexcept
    {
    #ifdef _WIN64
        return std::error_code(static_cast<int>(::GetLastError()), std::system_category());
    #else
        return std::error_code(errno, std::generic_category());
    #endif
    }






    //////////////////////////////////////////////////////////////////////////////////////////
    // Category implementations
    //
    // Header-only; the function-local statics give one instance per category across all translation units.

    namespace detail
    {
        class FileCategoryImpl : public std::error_category
        {
        public:
            const char* name() const noexcept override { return "zfile"; }

            std::string message(int nValue) const override
            {
                switch (static_cast<eFile>(nValue))
                {
                    case eFile::Misaligned: return "unbuffered I/O requires a sector aligned buffer, offset and size";
                    case eFile::EndOfFile:  return "end of file reached before the requested byte count";
                    case eFile::Unknown:    return "unknown error";
                }

                return "unrecognized zfile error " + std::to_string(nValue);
            }

            std::error_condition default_error_condition(int nValue) const noexcept override
            {
                if (static_cast<eFile>(nValue) == eFile::Misaligned)
                    return std::errc::invalid_argument;

                return std::error_condition(nValue, *this);
            }
        };

#ifdef ENABLE_HTTP
        class HTTPCategoryImpl : public std::error_category
        {
        public:
            const char* name() const noexcept override { return "http"; }

            std::string message(int nValue) const override
            {
                const std::string_view sText = HTTPStatusText(nValue);
                if (sText.empty())
                    return "HTTP status " + std::to_string(nValue);

                return std::string(sText);
            }

            std::error_condition default_error_condition(int nValue) const noexcept override
            {
                switch (nValue)
                {
                    case 401:
                    case 403:   return std::errc::permission_denied;
                    case 404:
                    case 410:   return std::errc::no_such_file_or_directory;
                    case 408:
                    case 504:   return std::errc::timed_out;
                    case 416:   return std::errc::invalid_seek;      // range outside the resource
                    case 429:   return std::errc::resource_unavailable_try_again;
                    case 501:   return std::errc::not_supported;
                    case 503:   return std::errc::resource_unavailable_try_again;
                    default:    break;
                }

                return std::error_condition(nValue, *this);
            }
        };

        class CurlCategoryImpl : public std::error_category
        {
        public:
            const char* name() const noexcept override { return "curl"; }

            std::string message(int nValue) const override
            {
                return curl_easy_strerror(static_cast<CURLcode>(nValue));
            }

            std::error_condition default_error_condition(int nValue) const noexcept override
            {
                switch (nValue)
                {
                case CURLE_COULDNT_RESOLVE_HOST:
                case CURLE_COULDNT_RESOLVE_PROXY:
                case CURLE_COULDNT_CONNECT:         return std::errc::host_unreachable;
                case CURLE_OPERATION_TIMEDOUT:      return std::errc::timed_out;
                case CURLE_RECV_ERROR:
                case CURLE_SEND_ERROR:              return std::errc::io_error;
                case CURLE_URL_MALFORMAT:           return std::errc::invalid_argument;
                case CURLE_WRITE_ERROR:             return std::errc::io_error;
                case CURLE_SSL_CONNECT_ERROR:       return std::errc::connection_refused;
                case CURLE_PEER_FAILED_VERIFICATION: // = CURLE_SSL_CACERT (deprecated alias, same value)
                case CURLE_SSL_CACERT_BADFILE:      return std::errc::permission_denied;
                case CURLE_TOO_MANY_REDIRECTS:      return std::errc::too_many_symbolic_link_levels;
                case CURLE_ABORTED_BY_CALLBACK:     return std::errc::operation_canceled;
                default:                            break;
                }
                return std::error_condition(nValue, *this);
            }
        };
#endif

    } // namespace detail

    inline const std::error_category& FileCategory() noexcept
    {
        static const detail::FileCategoryImpl category;
        return category;
    }

#ifdef ENABLE_HTTP
    inline const std::error_category& HTTPCategory() noexcept
    {
        static const detail::HTTPCategoryImpl category;
        return category;
    }

    inline const std::error_category& CurlCategory() noexcept
    {
        static const detail::CurlCategoryImpl category;
        return category;
    }
#endif

} // namespace ZError


// Opts eFile into std::error_code's implicit conversion.
namespace std
{
    template <>
    struct is_error_code_enum<ZError::eFile> : true_type {};
}
