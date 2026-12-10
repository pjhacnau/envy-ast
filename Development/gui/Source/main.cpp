/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: main.cpp
* Description: Application entry point of envy-ast-ui.
*
* Comment:
*   The program is built for the WINDOWS subsystem, so no console appears behind
*   it.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include <App.hpp>
#include <Platform.hpp>
#include <Window.hpp>

#include <exception>
#include <optional>
#include <string>
#include <vector>

namespace
{
    using envy_ast::ui::StartupFault;

    /** @brief What --help puts in front of the reader; there is no console for it. */
    std::string usage()
    {
        std::string text = envy_ast::ui::build::app_title;

        text += " ";
        text += envy_ast::ui::build::version;
        text += "\n\n";
        text += "    envy-ast-ui                 open the interface\n";
        text += "    envy-ast-ui <path>          open the interface on a project\n";
        text += "    envy-ast-ui <path> --run    ... and analyse it at once\n\n";
        text += "A project is a folder, a .sln, a .vcxproj or a compile_commands.json.\n\n";
        text += "Everything this interface reports is produced by running envy-ast.exe as a\n";
        text += "separate process; it analyses nothing itself. Every capability it offers\n";
        text += "is reachable from that command line.";

        return text;
    }

    /**
     * @brief Compose the message a bring-up failure is reported with.
     *
     * Three faults, three answers, because they are genuinely different
     * problems. Telling somebody on a Remote Desktop session to update their
     * display driver wastes their afternoon.
     *
     * @param fault  Which stage failed.
     * @param detail The stage and its code, to be quoted in a support request.
     * @return The dialog body.
     */
    std::string failure_text(StartupFault fault, const std::string& detail)
    {
        std::string body;

        switch (fault)
        {
        case StartupFault::NoVulkan:
            body = "envy-ast's interface needs a Vulkan-capable display driver, and this "
                   "machine does not appear to have one.\n\n"
                   "Vulkan comes from the graphics driver, not from envy-ast. Installing or "
                   "updating the driver for this machine's display adapter usually resolves "
                   "it. On a virtual machine, or over a Remote Desktop session, there may be "
                   "no such driver available at all.";
            break;

        case StartupFault::NoDevice:
            body = "envy-ast's interface found a Vulkan driver on this machine but no graphics "
                   "device it can draw with.\n\n"
                   "That usually means the display adapter does not support Vulkan, or that "
                   "this session has no adapter of its own - a Remote Desktop connection or a "
                   "virtual machine without GPU passthrough looks exactly like this.";
            break;

        case StartupFault::WindowSystem:
            body = "envy-ast's interface could not open a window on this machine.\n\n"
                   "This is a failure of the window system itself rather than of graphics, "
                   "which usually means the session has no desktop to draw on - a service "
                   "account, or a session that has been disconnected.";
            break;
        }

        body += "\n\nNothing is wrong with your project and no analysis has been lost. "
                "Everything this interface does is also available from the command line:\n\n"
                "    envy-ast --help\n\n"
                "Detail for a support request: ";
        body += detail;

        return body;
    }
} // namespace

/**
 * @brief Application entry point.
 * @param argc Argument count.
 * @param argv Arguments; an optional project path, or --help.
 * @return 0 on a clean exit, 2 on a usage error, 3 when the window could not be created.
 */
int main(int argc, char** argv)
{
    /* Not argv directly: on Windows the narrow argv is in the system ANSI code
       page, and a project folder named in Cyrillic then reaches a UTF-8 path
       conversion as bytes that are not UTF-8. That was an unhandled exception
       out of main and a process that vanished with no window and no message —
       the exact failure mode the viewer's design exists to prevent, arriving
       through a door nobody was watching. */
    const std::vector<std::string> arguments = envy_ast::ui::Platform::CommandLine(argc, argv);

    std::string opening;
    bool        at_once = false;

    for (std::size_t i = 1U; i < arguments.size(); ++i)
    {
        const std::string& argument = arguments[i];

        if (argument == "--help" || argument == "-h")
        {
            envy_ast::ui::Platform::ReportNotice(envy_ast::ui::build::app_title, usage());

            return 0;
        }

        /* Start the run without a click. It analyses exactly what pressing the
           button would, and exists so that the interface can be opened on a
           known project from a script — which is the only way this component
           can be looked at repeatably, the suite not covering it. A folder
           with no build file in it still has to be answered for in the dialog:
           nothing on disk states its flags. */
        if (argument == "--run")
        {
            at_once = true;
            continue;
        }

        if (!argument.empty() && argument.front() == '-')
        {
            envy_ast::ui::Platform::ReportFatal(envy_ast::ui::build::app_title,
                                              "Unknown option \"" + argument + "\".\n\n" +
                                                  usage());

            return 2;
        }

        opening = argument;
    }

    std::optional<envy_ast::ui::App> app;

    try
    {
        /* Sized to the intake screen rather than to the screens that will
           come after it: opening at a size the content does not fill reads as
           unfinished, and a window is far easier to enlarge than to justify.
           The size is in logical pixels — GLFW scales it for the monitor.

           660 was measured against the screen AT REST and not against the one
           it becomes: once a run starts, the progress bar and the sentence
           under it are added below the drop zone, and the sentence fell off the
           bottom edge. A screen has to be sized for its tallest state, which is
           the one the reader spends the run looking at. */
        app.emplace(envy_ast::ui::build::app_title, 1180, 790);
    }
    catch (const envy_ast::ui::StartupError& failure)
    {
        /* Nothing here may assume a window, a Vulkan loader or a graphics
           driver: by definition one of those is what did not work. Window has
           already torn down whatever it built, so this dialog is the only
           thing on screen. */
        envy_ast::ui::Platform::ReportFatal(std::string(envy_ast::ui::build::app_title) +
                                              " - cannot start the interface",
                                          failure_text(failure.Fault(), failure.what()));

        return 3;
    }
    catch (const std::exception& failure)
    {
        envy_ast::ui::Platform::ReportFatal(
            std::string(envy_ast::ui::build::app_title) + " - cannot start the interface",
            std::string("The interface could not start.\n\nDetail for a support request: ") +
                failure.what());

        return 3;
    }

    if (!opening.empty())
    {
        app->Open(opening, at_once);
    }

    return app->Run();
}
