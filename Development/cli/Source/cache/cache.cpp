/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: cache.cpp
* Description: Read and write the per-translation-unit result cache.
*
* Comment: One JSON file per entry, named by its key, under .envy-ast/cache/.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "cache.hpp"

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>

#include <glaze/glaze.hpp>
#include <llvm/ADT/ArrayRef.h>
#include <llvm/Support/SHA256.h>

#include <platform/platform.hpp>

namespace fs = std::filesystem;

namespace envy_ast
{
    namespace
    {
        std::string to_hex(const std::array<uint8_t, 32>& digest)
        {
            static const char* const digits = "0123456789abcdef";

            std::string text;
            text.reserve(digest.size() * 2U);

            for (const uint8_t byte : digest)
            {
                text.push_back(digits[byte >> 4U]);
                text.push_back(digits[byte & 0x0FU]);
            }

            return text;
        }

        std::string digest_of_text(const std::string& text)
        {
            llvm::SHA256 hasher;

            hasher.update(llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t*>(text.data()),
                                                  text.size()));

            return to_hex(hasher.final());
        }

        // The content of a file, hashed. An unreadable file yields an empty digest,
        // which never matches a stored one — so a header that has been deleted is a
        // miss rather than a hit, which is the safe direction.
        std::string digest_of_file(const std::string& path)
        {
            std::ifstream stream(path, std::ios::binary);
            if (!stream)
            {
                return std::string();
            }

            llvm::SHA256      hasher;
            std::vector<char> buffer(1U << 16);
            std::streamsize   read = 0;

            while (stream.good())
            {
                stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                read = stream.gcount();
                if (read > 0)
                {
                    hasher.update(
                        llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t*>(buffer.data()),
                                                static_cast<std::size_t>(read)));
                }
            }

            return to_hex(hasher.final());
        }

        // The running binary, identified by size and modification time rather than by
        // its content.
        //
        // Hashing 72 MB costs 63 ms, on a tool whose fastest complete run is 39 ms —
        // the guard would cost more than the work. Size and mtime change on every
        // relink, which is what has to be detected here: a detector change is exactly
        // the case where serving a stale answer would be silently wrong. This is a
        // cache key for a local build tree, not a security boundary.
        std::string identity_of_binary()
        {
            std::error_code ec;
            const fs::path  exe = executable_path();

            const uintmax_t size = fs::file_size(exe, ec);
            if (ec)
            {
                return std::string();
            }

            const fs::file_time_type written = fs::last_write_time(exe, ec);
            if (ec)
            {
                return std::string();
            }

            return exe.string() + '|' + std::to_string(size) + '|' +
                   std::to_string(written.time_since_epoch().count());
        }
    } // namespace

    std::string digest_of_source_file(const std::string& path)
    {
        return digest_of_file(path);
    }

    std::string fingerprint_of_run(const Catalog& catalog, const std::string& boolean_type,
                                   bool unused_header_macros)
    {
        // A format version, so that changing what an entry holds cannot make an old
        // entry readable as a new one. 2 since an entry carries Rule 2.5's header half;
        // 3 since it says whether the parse recovered from an error, and an object's
        // fact whether it lies in a stretch the compiler could not build whole; 4 since
        // a use records whether it names an entity of C language linkage, and a header
        // is recorded by the path the compiler resolved it to; 5 since it says whether
        // the build silenced part of the lifetime warnings MISRA C++ Rule 6.8.1 reads.
        std::string material = "envy-ast-cache-5\n";

        material += identity_of_binary();
        material += '\n';

        // The catalog as the run will use it — not the file it came from. A profile
        // re-categorizes guidelines before any source is parsed, and two runs whose
        // catalogs differ must not share entries.
        std::string catalog_json;
        if (glz::write_json(catalog.rules(), catalog_json))
        {
            return std::string(); // unserialisable catalog: no key, so no caching
        }
        material += digest_of_text(catalog_json);
        material += '\n';

        material += boolean_type;
        material += '\n';

        // Whether the run asks Rule 2.5 of the headers' macros. A unit analysed without
        // it recorded none of the facts that half reads, so an entry written by one kind
        // of run must never answer for the other.
        material += unused_header_macros ? "unused-header-macros" : "";

        return digest_of_text(material);
    }

    void UnitCache::open(const std::string& envy_ast_dir, const std::string& run_fingerprint)
    {
        if (envy_ast_dir.empty() || run_fingerprint.empty())
        {
            return;
        }

        // **Absolute, and this is not tidiness.** ClangTool::run changes the process's
        // working directory to each compile command's directory and restores it
        // afterwards, and run in parallel those restores race — the analyzer says so
        // where it joins the pool. A relative cache path therefore resolves against
        // whichever directory a worker happened to be left in: entries were written
        // into the *analysed project's* tree, a stray .envy-ast appeared beside somebody
        // else's source, and 27 of 33 units missed a cache they had just filled.
        std::error_code ec;
        const fs::path  path = fs::absolute(fs::path(envy_ast_dir) / "cache", ec);
        if (ec)
        {
            return;
        }

        fs::create_directories(path, ec);
        if (ec)
        {
            return; // no cache directory, so no caching; the run is otherwise unaffected
        }

        directory   = path.string();
        fingerprint = run_fingerprint;
        opened      = true;
    }

    bool UnitCache::is_open() const
    {
        return opened;
    }

    std::string UnitCache::key_for(const std::string&              source,
                                   const std::vector<std::string>& command) const
    {
        if (!opened)
        {
            return std::string();
        }

        const std::string content = digest_of_file(source);
        if (content.empty())
        {
            return std::string(); // unreadable source: let the parse report it
        }

        std::string material = fingerprint;

        material += '\n';
        material += source;
        material += '\n';

        // Verbatim, and every argument separated: two commands differing only in where
        // an argument boundary falls are different commands.
        for (const std::string& argument : command)
        {
            material += argument;
            material += '\x1f';
        }
        material += '\n';
        material += content;

        return digest_of_text(material);
    }

    bool UnitCache::load(const std::string& key, CachedUnit& entry) const
    {
        if (!opened || key.empty())
        {
            return false;
        }

        const fs::path path = fs::path(directory) / (key + ".json");
        std::ifstream  stream(path, std::ios::binary);
        if (!stream)
        {
            return false;
        }

        const std::string buffer((std::istreambuf_iterator<char>(stream)),
                                 std::istreambuf_iterator<char>());
        CachedUnit        stored;
        if (glz::read_json(stored, buffer))
        {
            return false;
        }

        // Every header the parse read has to still hold what it held. This is the half
        // of the key that cannot be computed before the first parse: what a unit
        // depends on is only known once it has been read.
        for (const CachedHeader& header : stored.headers)
        {
            if (digest_of_file(header.path) != header.digest)
            {
                return false;
            }
        }

        entry = std::move(stored);
        return true;
    }

    void UnitCache::save(const std::string& key, const CachedUnit& entry) const
    {
        if (!opened || key.empty())
        {
            return;
        }

        std::string buffer;
        if (glz::write_json(entry, buffer))
        {
            return;
        }

        // Written beside the entry and renamed over it, so that a run interrupted
        // half-way through a write leaves the previous entry rather than a truncated
        // one. A truncated entry would not parse and would be a miss, but a miss that
        // costs a parse every run afterwards is worth one rename to avoid.
        std::error_code ec;
        const fs::path  final     = fs::path(directory) / (key + ".json");
        const fs::path  temporary = fs::path(directory) / (key + ".json.tmp");

        {
            std::ofstream stream(temporary, std::ios::binary);
            if (!stream)
            {
                return;
            }
            stream.write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            if (!stream)
            {
                return;
            }
        }

        fs::rename(temporary, final, ec);
        if (ec)
        {
            fs::remove(temporary, ec);
        }
    }

    void UnitCache::sweep(const std::vector<std::string>& keys) const
    {
        if (!opened)
        {
            return;
        }

        const std::set<std::string> live(keys.begin(), keys.end());
        std::error_code             ec;
        std::string                 stem;

        for (const fs::directory_entry& file : fs::directory_iterator(directory, ec))
        {
            if (ec)
            {
                return;
            }

            if (file.path().extension() != ".json")
            {
                continue;
            }

            stem = file.path().stem().string();
            if (live.count(stem) == 0U)
            {
                fs::remove(file.path(), ec);
            }
        }
    }
} // namespace envy_ast
