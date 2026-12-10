/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: PlanDocument.hpp
* Description: The analyser's plan schema, mirrored, for the two files that use
*              it.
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

#include <glaze/glaze.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    namespace plan
    {
        /** @brief Who agreed a deviation, and when. Empty `by` means a proposal. */
        struct Approval
        {
            std::string by;
            std::string date;
        };

        /** @brief The parties to the plan. Documentation; nothing reads it. */
        struct Agreement
        {
            std::string supplier;
            std::string acquirer;
            std::string date;
        };

        /** @brief One guideline judged at a different category, project-wide. */
        struct Recategorization
        {
            std::string guideline;
            std::string to;
            std::string rationale;
        };

        /** @brief Where a deviation points when it is about one finding. */
        struct DeviationAnchor
        {
            std::string file;
            uint32_t    line = 0U;
            std::string text;
        };

        /** @brief A scoped, justified permission to violate one guideline. */
        struct Deviation
        {
            std::string     guideline;
            std::string     scope;
            DeviationAnchor anchor;
            std::string     rationale;
            std::string     precautions;
            Approval        approved;
        };

        /** @brief A whole plan, as either file spells one. */
        struct Profile
        {
            std::optional<std::string>    schema;
            std::string                   name;
            std::string                   extends;
            std::string                   standard;
            Agreement                     agreed;
            std::vector<Recategorization> recategorize;
            std::vector<Deviation>        deviations;
        };
    } // namespace plan
} // namespace envy_ast::ui

/* "$schema" is not a legal member name, so it is named here. It is optional: a
   file this window creates carries none, because a project's plan is committed
   and cannot know where the program that reads it is installed, and the schema
   lives beside the program. A file that already carries one keeps it, since the
   project put it there. An absent value is not written back. This
   specialisation and the one in profile.cpp are the same wire format written
   twice, which is the one duplication this header cannot remove. */
template <> struct glz::meta<envy_ast::ui::plan::Profile>
{
    using T = envy_ast::ui::plan::Profile;

    static constexpr auto value = object("$schema", &T::schema,            //
                                         "name", &T::name,                 //
                                         "extends", &T::extends,           //
                                         "standard", &T::standard,         //
                                         "agreed", &T::agreed,             //
                                         "recategorize", &T::recategorize, //
                                         "deviations", &T::deviations);
};
