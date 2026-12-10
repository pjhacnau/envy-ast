/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Tree.hpp
* Description: The project's files, as a tree, with what was found in each.
*
* Comment:
*   The left panel of the project page, and the only control over scope: a
*   directory selects everything beneath it, a file selects that file, and the
*   metrics band and the findings list both follow it.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#pragma once

#include <Report.hpp>

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /*
     *   One row of the tree: a directory or a file.
     *
     *   `path` is spelled exactly as the analyser spells it — absolute, forward
     *   slashes — so that scoping is a string comparison against a finding's own
     *   location and never a re-derivation of it.
     */
    struct TreeNode
    {
        std::string name;                 ///< What to show, UTF-8.
        std::string path;                 ///< Absolute, forward-slashed.
        std::string prefix;               ///< `path` + '/', for directories only.

        std::vector<uint32_t> children;   ///< Indices into Nodes().
        uint32_t              parent = 0U; ///< Index of the parent, kNoNode for the root.
        uint32_t              depth  = 0U; ///< How deep, for indentation.

        uint32_t findings  = 0U;                    ///< Located at or beneath this node.
        Category worst     = Category::Unknown;     ///< The worst among them.
        bool     directory = false;                 ///< Whether it has children.
        bool     open      = true;                  ///< Whether it is expanded.
    };

    /*
     *   The project tree, and the selection that scopes the page.
     */
    class Tree
    {
    public: // Building
        /**
         * @brief Build the tree from one run's report.
         * @param root   The project root, as UTF-8; the tree hangs off it.
         * @param report What the analyser said.
         */
        void Build(const std::string& root, const Report& report);

        /** @brief Forget the tree and the selection. */
        void Clear();

        /** @brief Whether there is anything to draw. */
        bool Empty() const
        {
            return nodes.empty();
        }

    public: // Reading
        /** @brief Every node, parents before children. */
        const std::vector<TreeNode>& Nodes() const
        {
            return nodes;
        }

        /** @brief The root node's index, or kNoNode when the tree is empty. */
        uint32_t Root() const
        {
            return nodes.empty() ? kNoNode : 0U;
        }

        /** @brief The selected node, or kNoNode. */
        uint32_t Selected() const
        {
            return selected;
        }

        /**
         * @brief Select a node, which is what sets the page's scope.
         * @param node Index into Nodes(), or kNoNode to select nothing.
         */
        void Select(uint32_t node);

        /**
         * @brief Expand or collapse a directory.
         * @param node Index into Nodes().
         */
        void Toggle(uint32_t node);

        /**
         * @brief Which node each finding was filed under, in the report's order.
         *
         * Filled while the tree is built, so that scoping a page to a selection
         * is a walk up a parent chain rather than a string comparison per
         * finding per frame. It is also the only account of the two that can be
         * right: a finding whose path did not match the root still has a node,
         * and a prefix test on the root would say it has none.
         *
         * @return One node index per finding; kNoNode where a file was dropped.
         */
        const std::vector<uint32_t>& FindingNodes() const
        {
            return finding_node;
        }

        /**
         * @brief Whether one node is the given node or lies beneath it.
         * @param node     The node in question.
         * @param ancestor The scope.
         * @return true when `node` is within `ancestor`.
         */
        bool IsWithin(uint32_t node, uint32_t ancestor) const;

        /** @brief The root's path, which may not be the one Build() was given. */
        const std::string& RootPath() const
        {
            return root_path;
        }

        /**
         * @brief How to name the selected scope on the page.
         * @param node Index into Nodes().
         * @return The node's name, or "the project" for the root; never null.
         */
        const char* ScopeName(uint32_t node) const;

    public: // Bounds
        /** @brief No node. */
        static constexpr uint32_t kNoNode = 0xFFFFFFFFU;

        /**
         * @brief Above this many nodes, the tree opens fully collapsed.
         *
         * The user's decision, 2026-09-08. Every directory *inside* the
         * project starts closed, so a reader sees the first level and goes
         * down into it. musl builds 1 512 files across 200-odd directories;
         * expanded, the panel is a wall that says nothing about where to look.
         * The root itself stays open — collapsing that too leaves one row above
         * an empty panel, which reads as a tree that failed to load.
         */
        static constexpr size_t kCollapseAbove = 20U;

    private: // Building
        /**
         * @brief Find or create the directory chain a file hangs off.
         * @param relative The file's path relative to the root, forward-slashed.
         * @return Index of the file's node.
         */
        uint32_t Insert(const std::string& relative);

        /**
         * @brief Order every node's children: directories first, then by name.
         */
        void Sort();

        /**
         * @brief The deepest directory every covered file lies under.
         *
         * Used when the root the caller gave holds none of them, which happens
         * whenever a compilation database names sources outside the folder it
         * sits in. Derived from the analyser's own paths, so the tree still
         * describes what the run actually read.
         *
         * @param covered Every file the run touched, forward-slashed.
         * @return The common directory, or an empty string when there is none.
         */
        static std::string CommonDirectory(const std::set<std::string>& covered);

    private:                              // State
        std::vector<TreeNode> nodes;      ///< The tree, index 0 being the root.
        std::vector<uint32_t> finding_node; ///< One node per finding, in report order.
        uint32_t              selected = kNoNode; ///< What the page is scoped to.
        std::string           root_path; ///< The root, forward-slashed, no trailing slash.
    };
} // namespace envy_ast::ui
