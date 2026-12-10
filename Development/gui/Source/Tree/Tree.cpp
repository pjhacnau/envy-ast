/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Tree.cpp
* Description: Building the project tree from what one run covered.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "Tree.hpp"

#include <algorithm>
#include <set>
#include <unordered_map>

namespace envy_ast::ui
{
    namespace
    {
        /**
         * @brief Put a path into the spelling the analyser uses.
         * @param text A path as UTF-8.
         * @return The same path, forward-slashed and without a trailing slash.
         */
        std::string normalise(const std::string& text)
        {
            std::string answer = text;

            for (char& letter : answer)
            {
                if (letter == '\\')
                {
                    letter = '/';
                }
            }

            while ((answer.size() > 1U) && (answer.back() == '/'))
            {
                answer.pop_back();
            }

            return answer;
        }

        /**
         * @brief The last component of a path.
         * @param path A forward-slashed path.
         * @return The component, or the whole path when it has no slash.
         */
        std::string leaf_of(const std::string& path)
        {
            const size_t slash = path.find_last_of('/');

            if (slash == std::string::npos)
            {
                return path;
            }

            return path.substr(slash + 1U);
        }
    } // namespace

    void Tree::Clear()
    {
        nodes.clear();
        finding_node.clear();
        root_path.clear();

        selected = kNoNode;
    }

    void Tree::Select(uint32_t node)
    {
        if ((node != kNoNode) && (static_cast<size_t>(node) >= nodes.size()))
        {
            return;
        }

        selected = node;
    }

    void Tree::Toggle(uint32_t node)
    {
        if (static_cast<size_t>(node) >= nodes.size())
        {
            return;
        }

        if (!nodes[node].directory)
        {
            return;
        }

        nodes[node].open = !nodes[node].open;
    }

    bool Tree::IsWithin(uint32_t node, uint32_t ancestor) const
    {
        if ((node == kNoNode) || (ancestor == kNoNode))
        {
            return false;
        }

        uint32_t walk = node;

        while (walk != kNoNode)
        {
            if (walk == ancestor)
            {
                return true;
            }

            if (static_cast<size_t>(walk) >= nodes.size())
            {
                return false;
            }

            walk = nodes[walk].parent;
        }

        return false;
    }

    std::string Tree::CommonDirectory(const std::set<std::string>& covered)
    {
        if (covered.empty())
        {
            return std::string();
        }

        /* An ordered set, so the shortest common prefix of the whole set is the
           common prefix of its first and last members. */
        const std::string& first = *covered.begin();
        const std::string& last  = *covered.rbegin();

        size_t same = 0U;

        while ((same < first.size()) && (same < last.size()) && (first[same] == last[same]))
        {
            ++same;
        }

        std::string prefix = first.substr(0U, same);

        const size_t slash = prefix.find_last_of('/');

        if (slash == std::string::npos)
        {
            return std::string();
        }

        return prefix.substr(0U, slash);
    }

    const char* Tree::ScopeName(uint32_t node) const
    {
        if (static_cast<size_t>(node) >= nodes.size())
        {
            return "nothing";
        }

        return nodes[node].name.c_str();
    }

    uint32_t Tree::Insert(const std::string& relative)
    {
        uint32_t parent = 0U;
        size_t   start  = 0U;

        while (start < relative.size())
        {
            size_t slash = relative.find('/', start);
            bool   last  = (slash == std::string::npos);

            if (last)
            {
                slash = relative.size();
            }

            const std::string component = relative.substr(start, slash - start);

            if (component.empty())
            {
                start = slash + 1U;
                continue;
            }

            const std::string path = nodes[parent].path + "/" + component;

            uint32_t found = kNoNode;

            for (const uint32_t child : nodes[parent].children)
            {
                if (nodes[child].path == path)
                {
                    found = child;
                    break;
                }
            }

            if (found == kNoNode)
            {
                TreeNode node;

                node.name      = component;
                node.path      = path;
                node.parent    = parent;
                node.depth     = nodes[parent].depth + 1U;
                node.directory = !last;

                if (node.directory)
                {
                    node.prefix = path + "/";
                }

                found = static_cast<uint32_t>(nodes.size());

                nodes.push_back(std::move(node));
                nodes[parent].children.push_back(found);
            }

            parent = found;
            start  = slash + 1U;
        }

        return parent;
    }

    void Tree::Sort()
    {
        for (TreeNode& node : nodes)
        {
            std::sort(node.children.begin(), node.children.end(),
                      [this](uint32_t left, uint32_t right)
                      {
                          if (nodes[left].directory != nodes[right].directory)
                          {
                              return nodes[left].directory;
                          }

                          return nodes[left].name < nodes[right].name;
                      });
        }
    }

    void Tree::Build(const std::string& root, const Report& report)
    {
        Clear();

        root_path = normalise(root);

        /* Every file the run covered, in one ordered set: the metrics document
           names what was measured and the findings name where they are, and
           neither is a superset of the other. Ordered, so that a tree built
           twice from the same report is the same tree -- and so that the common
           prefix below is the first and last member's. */
        std::set<std::string> covered;

        for (const FileMetrics& measured : report.Files())
        {
            covered.insert(measured.file);
        }

        for (const Finding& finding : report.Findings())
        {
            if (!finding.path.empty())
            {
                covered.insert(finding.path);
            }
        }

        /* The root the caller gave is where the reader pointed envy-ast; the paths
           in the report are where the analyser actually read. They differ
           whenever a compilation database names sources outside the folder it
           sits in, and a tree rooted at a directory holding none of them shows
           every file as an orphan. Re-root on what the run covered, which is
           the account that is true either way. */
        bool holds_any = false;

        for (const std::string& file : covered)
        {
            if (file.compare(0U, root_path.size() + 1U, root_path + "/") == 0)
            {
                holds_any = true;
                break;
            }
        }

        if (!holds_any)
        {
            const std::string common = CommonDirectory(covered);

            if (!common.empty())
            {
                root_path = common;
            }
        }

        TreeNode top;

        top.name      = leaf_of(root_path);
        top.path      = root_path;
        top.prefix    = root_path + "/";
        top.parent    = kNoNode;
        top.depth     = 0U;
        top.directory = true;

        if (top.name.empty())
        {
            top.name = root_path;
        }

        nodes.push_back(std::move(top));

        std::unordered_map<std::string, uint32_t> by_path;
        by_path.reserve(covered.size() * 2U);

        for (const std::string& file : covered)
        {
            uint32_t node = kNoNode;

            if (file.compare(0U, nodes[0].prefix.size(), nodes[0].prefix) == 0)
            {
                node = Insert(file.substr(nodes[0].prefix.size()));
            }
            else
            {
                /* Outside the project root — a header from elsewhere in the
                   build. It is shown at the top level under its own full name
                   rather than being hidden, because a finding the reader cannot
                   navigate to looks like a finding that is not there. */
                TreeNode outside;

                outside.name      = file;
                outside.path      = file;
                outside.parent    = 0U;
                outside.depth     = 1U;
                outside.directory = false;

                node = static_cast<uint32_t>(nodes.size());

                nodes.push_back(std::move(outside));
                nodes[0].children.push_back(node);
            }

            if (node != kNoNode)
            {
                by_path.emplace(file, node);
            }
        }

        finding_node.assign(report.Findings().size(), kNoNode);

        for (size_t i = 0U; i < report.Findings().size(); ++i)
        {
            const Finding& finding = report.Findings()[i];

            const auto found = by_path.find(finding.path);

            if (found == by_path.end())
            {
                continue;
            }

            finding_node[i] = found->second;

            uint32_t walk = found->second;

            while (walk != kNoNode)
            {
                TreeNode& node = nodes[walk];

                ++node.findings;

                if (Report::MoreSevere(finding.category, node.worst))
                {
                    node.worst = finding.category;
                }

                walk = node.parent;
            }
        }

        /* `worst` is left Unknown where nothing was found, and the page draws
           that row Clean. It is deliberately not stored as a category: Clean is
           the absence of a finding, and MISRA has no such category — writing one
           into this field would put a word in the standard's mouth. */

        Sort();

        /* A large tree opens collapsed, root included: one row, with the count
           that says how much is under it. */
        if (nodes.size() > kCollapseAbove)
        {
            for (size_t i = 1U; i < nodes.size(); ++i)
            {
                nodes[i].open = false;
            }
        }

        selected = 0U;
    }
} // namespace envy_ast::ui
