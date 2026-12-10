/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: render.hpp
* Description: The evidence model set as envy-ast-evidence.pdf.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#pragma once

#include <cstddef>
#include <cstdint>

#include <string>

#include <date/date.hpp>
#include <evidence/evidence.hpp>

namespace envy_ast
{
    /*
     *   What the PDF prints beyond the model: the issue's date and number, which the
     *   JSON deliberately does not carry, and where the faces are.
     */
    struct EvidencePdfInputs
    {
        const ComplianceEvidence* evidence = nullptr;
        Date                      issue_date;
        uint32_t                  issue = 0U; // 0: not stated, and hatched

        // The project's name is not here: it is the evidence's own
        // (ComplianceEvidence::project_name, from --project-name=), because the JSON
        // carries what the PDF prints. Empty, page 1 hatches it "not stated" and the
        // page header leaves it out.

        // SHA-256 of envy-ast-evidence.json, which E.2 prints as its last row and
        // which is not part of the document ID: the JSON carries the ID.
        std::string json_sha256;

        std::string fonts_directory;
    };

    /*
     *   The rendered document, and the box registry it was checked against.
     */
    struct EvidencePdf
    {
        std::string bytes;
        std::size_t pages = 0U;

        // One line per placed run of text: page, field, box and the text as drawn.
        // Diagnostic, for ENVY_AST_EVIDENCE_TRACE and the tests; never part of the
        // document.
        std::string trace;
    };

    /**
     * @brief  Set the evidence as a PDF/A-2b document.
     * @param  inputs  The finalized model, the issue, and the faces.
     * @param  out     Receives the document.
     * @param  problem Says what failed: a face that cannot be read, a label of
     *                 envy-ast's own that no face can draw, a line that does not add
     *                 up, or text that does not fit where it is set.
     * @return false when no document may be written; the caller exits 3.
     */
    bool compose_evidence_pdf(const EvidencePdfInputs& inputs, EvidencePdf& out,
                              std::string& problem);
} // namespace envy_ast
