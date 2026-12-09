/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Window.cpp
* Description: Host window implementation (GLFW + Vulkan + ImGui).
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Change
* 07.09.2026    Zaikin I.            Draft
* 17.09.2026    Zaikin I.            ENVY_AST_UI_SCALE, so the interface can be
*                                    photographed at a size the screen cannot
*                                    otherwise give it
* 29.11.2026    Zaikin I.            Opens at its content's height; a caret in both themes
* ****************************************************************************
*/

#include "Window.hpp"
#include <Platform.hpp>

#include <imgui.h>
#include <imgui_impl_vulkan.h> /* pulls <volk.h> (IMGUI_IMPL_VULKAN_USE_VOLK) */
#include <imgui_impl_glfw.h>

#include <GLFW/glfw3.h> /* GLFW_INCLUDE_NONE comes from the build definitions */
#include <volk.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h> /* GET_X_LPARAM / GET_Y_LPARAM */
#include <dwmapi.h>   /* DwmExtendFrameIntoClientArea */
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h> /* glfwGetWin32Window */
#undef IsMaximized            /* winuser.h macro collides with Window::IsMaximized() */
#undef IsMinimized
#endif

namespace envy_ast::ui
{
    namespace
    {
        VkAllocationCallbacks* g_allocator      = nullptr;
        VkInstance             g_instance       = VK_NULL_HANDLE;
        VkPhysicalDevice       g_physicalDevice = VK_NULL_HANDLE;
        VkDevice               g_device         = VK_NULL_HANDLE;
        std::uint32_t          g_queueFamily    = static_cast<std::uint32_t>(-1);
        VkQueue                g_queue          = VK_NULL_HANDLE;
        VkPipelineCache        g_pipelineCache  = VK_NULL_HANDLE;
        VkDescriptorPool       g_descriptorPool = VK_NULL_HANDLE;

        ImGui_ImplVulkanH_Window g_windowData;
        std::uint32_t            g_minImageCount    = 3; /* triple-buffered for smooth pacing */
        bool                     g_swapChainRebuild = false;

        /* Background clear colour, updated by the active theme. */
        float g_clear[4] = { 0.098f, 0.106f, 0.118f, 1.00f };

        /* The style as ApplyLayout left it, before any DPI scaling. ScaleAllSizes
           multiplies in place and touches size fields this file never sets, so
           re-scaling a live style compounds; every scale is applied to this. */
        ImGuiStyle g_pristine;
        bool       g_pristineTaken = false;

#ifdef _WIN32
        WNDPROC g_glfwWndProc  = nullptr; ///< Original GLFW window procedure.
#endif
        int     g_capHeight    = 0;       ///< Caption height (client px), set by the interface.
        int     g_capDragRight = 0;       ///< Right edge of the draggable strip (client px).

        /* The last thing GLFW complained about, so a failure can quote it. */
        std::string g_glfwError;

        /**
         * @brief Name a VkResult, so a support request can be searched for.
         * @param result The result.
         * @return Its name, or "VkResult" when it is not one of the ones that matter.
         */
        const char* vk_result_name(VkResult result)
        {
            switch (result)
            {
            case VK_SUCCESS:
                return "VK_SUCCESS";
            case VK_NOT_READY:
                return "VK_NOT_READY";
            case VK_TIMEOUT:
                return "VK_TIMEOUT";
            case VK_INCOMPLETE:
                return "VK_INCOMPLETE";
            case VK_ERROR_OUT_OF_HOST_MEMORY:
                return "VK_ERROR_OUT_OF_HOST_MEMORY";
            case VK_ERROR_OUT_OF_DEVICE_MEMORY:
                return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
            case VK_ERROR_INITIALIZATION_FAILED:
                return "VK_ERROR_INITIALIZATION_FAILED";
            case VK_ERROR_DEVICE_LOST:
                return "VK_ERROR_DEVICE_LOST";
            case VK_ERROR_LAYER_NOT_PRESENT:
                return "VK_ERROR_LAYER_NOT_PRESENT";
            case VK_ERROR_EXTENSION_NOT_PRESENT:
                return "VK_ERROR_EXTENSION_NOT_PRESENT";
            case VK_ERROR_FEATURE_NOT_PRESENT:
                return "VK_ERROR_FEATURE_NOT_PRESENT";
            case VK_ERROR_INCOMPATIBLE_DRIVER:
                return "VK_ERROR_INCOMPATIBLE_DRIVER";
            case VK_ERROR_SURFACE_LOST_KHR:
                return "VK_ERROR_SURFACE_LOST_KHR";
            case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR:
                return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
            case VK_ERROR_OUT_OF_DATE_KHR:
                return "VK_ERROR_OUT_OF_DATE_KHR";
            default:
                break;
            }

            return "VkResult";
        }

        /**
         * @brief Compose the detail line a failure is quoted by.
         * @param stage  What was being attempted, from a closed set of phrases.
         * @param result The code it failed with.
         * @return "<stage>, VK_ERROR_INCOMPATIBLE_DRIVER (-9)".
         */
        std::string detail_of(const char* stage, VkResult result)
        {
            return std::string(stage) + ", " + vk_result_name(result) + " (" +
                   std::to_string(static_cast<int>(result)) + ")";
        }

        /**
         * @brief Fail bring-up unless a Vulkan call succeeded.
         * @param result The result to check.
         * @param stage  What was being attempted.
         * @param fault  Which message the reader should get.
         */
        void require_vk(VkResult result, const char* stage, StartupFault fault)
        {
            if (result != VK_SUCCESS)
            {
                throw StartupError(fault, detail_of(stage, result));
            }
        }

        /**
         * @brief What Dear ImGui is given as its result check: deliberately silent.
         *
         * Aborting here would take a running interface down over an error the
         * frame loop already handles (a stale swapchain) or one it can survive
         * (a dropped frame). Nothing this reports is actionable at the point it
         * is reported, and a static analyser's front end should not be the thing
         * that crashes on somebody's laptop.
         *
         * @param result The result ImGui obtained.
         */
        void report_vk(VkResult result)
        {
            (void)result;
        }

        /**
         * @brief GLFW error callback; keeps the text for a failure to quote.
         * @param error       GLFW error code.
         * @param description Human-readable message.
         */
        void glfw_error_callback(int error, const char* description)
        {
            g_glfwError = "GLFW error " + std::to_string(error) + ": " +
                          (description != nullptr ? description : "(no description)");
        }

        /**
         * @brief Whether `extension` is present in `properties`.
         * @param properties Enumerated instance extensions.
         * @param extension  Extension name to look for.
         * @return true if available.
         */
        bool is_extension_available(const ImVector<VkExtensionProperties>& properties,
                                    const char*                            extension)
        {
            for (const VkExtensionProperties& property : properties)
            {
                if (std::strcmp(property.extensionName, extension) == 0)
                {
                    return true;
                }
            }

            return false;
        }

        /**
         * @brief Create the Vulkan instance, pick a GPU and queue family, make the pool.
         * @param exts      Required instance extensions (from GLFW).
         * @param ext_count Number of extensions.
         */
        void setup_vulkan(const char** exts, std::uint32_t ext_count)
        {
            ImVector<const char*> instance_extensions;

            for (std::uint32_t i = 0; i < ext_count; ++i)
            {
                instance_extensions.push_back(exts[i]);
            }

            /* Instance */
            {
                VkInstanceCreateInfo create_info = {};
                create_info.sType                = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;

                std::uint32_t                   properties_count = 0;
                ImVector<VkExtensionProperties> properties;

                vkEnumerateInstanceExtensionProperties(nullptr, &properties_count, nullptr);
                properties.resize(static_cast<int>(properties_count));

                require_vk(vkEnumerateInstanceExtensionProperties(nullptr, &properties_count,
                                                                  properties.Data),
                           "vkEnumerateInstanceExtensionProperties", StartupFault::NoVulkan);

                if (is_extension_available(
                        properties, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
                {
                    instance_extensions.push_back(
                        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
                }

                create_info.enabledExtensionCount =
                    static_cast<std::uint32_t>(instance_extensions.Size);
                create_info.ppEnabledExtensionNames = instance_extensions.Data;

                require_vk(vkCreateInstance(&create_info, g_allocator, &g_instance),
                           "vkCreateInstance", StartupFault::NoVulkan);

                /* volk now routes every vk* call through this instance's pointers. */
                volkLoadInstance(g_instance);
            }

            /* Physical device. Counted here rather than left to
               ImGui_ImplVulkanH_SelectPhysicalDevice, whose only guard against
               zero is an IM_ASSERT — that is, assert(), which is compiled out of
               every configuration this product ships. */
            {
                std::uint32_t gpu_count = 0;

                require_vk(vkEnumeratePhysicalDevices(g_instance, &gpu_count, nullptr),
                           "vkEnumeratePhysicalDevices", StartupFault::NoDevice);

                if (gpu_count == 0U)
                {
                    throw StartupError(StartupFault::NoDevice,
                                       "no Vulkan physical device, 0 devices enumerated");
                }
            }

            g_physicalDevice = ImGui_ImplVulkanH_SelectPhysicalDevice(g_instance);

            if (g_physicalDevice == VK_NULL_HANDLE)
            {
                throw StartupError(StartupFault::NoDevice,
                                   "no suitable Vulkan physical device");
            }

            g_queueFamily = ImGui_ImplVulkanH_SelectQueueFamilyIndex(g_physicalDevice);

            if (g_queueFamily == static_cast<std::uint32_t>(-1))
            {
                throw StartupError(StartupFault::NoDevice, "no graphics queue family");
            }

            /* Logical device with one graphics queue */
            {
                ImVector<const char*> device_extensions;
                device_extensions.push_back("VK_KHR_swapchain");

                const float             queue_priority[] = { 1.0f };
                VkDeviceQueueCreateInfo queue_info[1]    = {};

                queue_info[0].sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
                queue_info[0].queueFamilyIndex = g_queueFamily;
                queue_info[0].queueCount       = 1;
                queue_info[0].pQueuePriorities = queue_priority;

                VkDeviceCreateInfo create_info = {};

                create_info.sType                = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
                create_info.queueCreateInfoCount = 1;
                create_info.pQueueCreateInfos    = queue_info;
                create_info.enabledExtensionCount =
                    static_cast<std::uint32_t>(device_extensions.Size);
                create_info.ppEnabledExtensionNames = device_extensions.Data;

                require_vk(
                    vkCreateDevice(g_physicalDevice, &create_info, g_allocator, &g_device),
                    "vkCreateDevice", StartupFault::NoDevice);

                vkGetDeviceQueue(g_device, g_queueFamily, 0, &g_queue);
            }

            /* Descriptor pool sized for ImGui's font and image descriptors */
            {
                VkDescriptorPoolSize pool_sizes[] = {
                    { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                      IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE },
                    { VK_DESCRIPTOR_TYPE_SAMPLER, IMGUI_IMPL_VULKAN_MINIMUM_SAMPLER_POOL_SIZE },
                };

                VkDescriptorPoolCreateInfo pool_info = {};

                pool_info.sType   = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
                pool_info.flags   = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
                pool_info.maxSets = 0;

                for (VkDescriptorPoolSize& pool_size : pool_sizes)
                {
                    pool_info.maxSets += pool_size.descriptorCount;
                }

                pool_info.poolSizeCount = static_cast<std::uint32_t>(IM_COUNTOF(pool_sizes));
                pool_info.pPoolSizes    = pool_sizes;

                require_vk(vkCreateDescriptorPool(g_device, &pool_info, g_allocator,
                                                  &g_descriptorPool),
                           "vkCreateDescriptorPool", StartupFault::NoDevice);
            }
        }

        /**
         * @brief Select the surface format and present mode, and create the swapchain.
         * @param wd      ImGui Vulkan window data to fill.
         * @param surface The window surface.
         * @param width   Framebuffer width.
         * @param height  Framebuffer height.
         */
        void setup_vulkan_window(ImGui_ImplVulkanH_Window* wd, VkSurfaceKHR surface, int width,
                                 int height)
        {
            wd->Surface = surface;

            VkBool32 supported = VK_FALSE;

            vkGetPhysicalDeviceSurfaceSupportKHR(g_physicalDevice, g_queueFamily, wd->Surface,
                                                 &supported);

            if (supported != VK_TRUE)
            {
                throw StartupError(StartupFault::NoDevice,
                                   "no presentation support on the selected queue family");
            }

            const VkFormat request_formats[] = { VK_FORMAT_B8G8R8A8_UNORM,
                                                 VK_FORMAT_R8G8B8A8_UNORM,
                                                 VK_FORMAT_B8G8R8_UNORM,
                                                 VK_FORMAT_R8G8B8_UNORM };

            wd->SurfaceFormat = ImGui_ImplVulkanH_SelectSurfaceFormat(
                g_physicalDevice, wd->Surface, request_formats,
                static_cast<std::size_t>(IM_COUNTOF(request_formats)),
                VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);

            /* Prefer MAILBOX (triple-buffered, tear-free, avoids FIFO's 60->30
               pacing cliff); fall back to FIFO, which is always available. */
            VkPresentModeKHR present_modes[] = { VK_PRESENT_MODE_MAILBOX_KHR,
                                                 VK_PRESENT_MODE_FIFO_KHR };

            wd->PresentMode = ImGui_ImplVulkanH_SelectPresentMode(
                g_physicalDevice, wd->Surface, &present_modes[0], IM_COUNTOF(present_modes));

            ImGui_ImplVulkanH_CreateOrResizeWindow(g_instance, g_physicalDevice, g_device, wd,
                                                   g_queueFamily, g_allocator, width, height,
                                                   g_minImageCount, 0);
        }

        /** @brief Destroy the swapchain window and its surface. */
        void cleanup_vulkan_window()
        {
            if (g_instance == VK_NULL_HANDLE || g_device == VK_NULL_HANDLE)
            {
                return;
            }

            ImGui_ImplVulkanH_DestroyWindow(g_instance, g_device, &g_windowData, g_allocator);

            /* The surface is ours (glfwCreateWindowSurface), so we destroy it. */
            if (g_windowData.Surface != VK_NULL_HANDLE)
            {
                vkDestroySurfaceKHR(g_instance, g_windowData.Surface, g_allocator);
                g_windowData.Surface = VK_NULL_HANDLE;
            }
        }

        /** @brief Destroy the descriptor pool, logical device and instance. */
        void cleanup_vulkan()
        {
            if (g_descriptorPool != VK_NULL_HANDLE)
            {
                vkDestroyDescriptorPool(g_device, g_descriptorPool, g_allocator);
                g_descriptorPool = VK_NULL_HANDLE;
            }

            if (g_device != VK_NULL_HANDLE)
            {
                vkDestroyDevice(g_device, g_allocator);
                g_device = VK_NULL_HANDLE;
            }

            if (g_instance != VK_NULL_HANDLE)
            {
                vkDestroyInstance(g_instance, g_allocator);
                g_instance = VK_NULL_HANDLE;
            }
        }

        /**
         * @brief Record and submit the command buffer for one frame.
         * @param wd        ImGui Vulkan window data.
         * @param draw_data ImGui draw data to render.
         */
        void frame_render(ImGui_ImplVulkanH_Window* wd, ImDrawData* draw_data)
        {
            VkSemaphore image_acquired =
                wd->FrameSemaphores[wd->SemaphoreIndex].ImageAcquiredSemaphore;
            VkSemaphore render_complete =
                wd->FrameSemaphores[wd->SemaphoreIndex].RenderCompleteSemaphore;

            VkResult err =
                vkAcquireNextImageKHR(g_device, wd->Swapchain, UINT64_MAX, image_acquired,
                                      VK_NULL_HANDLE, &wd->FrameIndex);

            if (err == VK_ERROR_OUT_OF_DATE_KHR || err == VK_SUBOPTIMAL_KHR)
            {
                g_swapChainRebuild = true;
            }

            if (err == VK_ERROR_OUT_OF_DATE_KHR)
            {
                return;
            }

            ImGui_ImplVulkanH_Frame* fd = &wd->Frames[wd->FrameIndex];

            vkWaitForFences(g_device, 1, &fd->Fence, VK_TRUE, UINT64_MAX);
            vkResetFences(g_device, 1, &fd->Fence);
            vkResetCommandPool(g_device, fd->CommandPool, 0);

            VkCommandBufferBeginInfo begin_info = {};

            begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(fd->CommandBuffer, &begin_info);

            VkRenderPassBeginInfo rp_info = {};

            rp_info.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            rp_info.renderPass               = wd->RenderPass;
            rp_info.framebuffer              = fd->Framebuffer;
            rp_info.renderArea.extent.width  = wd->Width;
            rp_info.renderArea.extent.height = wd->Height;
            rp_info.clearValueCount          = 1;
            rp_info.pClearValues             = &wd->ClearValue;
            vkCmdBeginRenderPass(fd->CommandBuffer, &rp_info, VK_SUBPASS_CONTENTS_INLINE);

            ImGui_ImplVulkan_RenderDrawData(draw_data, fd->CommandBuffer);

            vkCmdEndRenderPass(fd->CommandBuffer);

            VkPipelineStageFlags wait_stage  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            VkSubmitInfo         submit_info = {};

            submit_info.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit_info.waitSemaphoreCount   = 1;
            submit_info.pWaitSemaphores      = &image_acquired;
            submit_info.pWaitDstStageMask    = &wait_stage;
            submit_info.commandBufferCount   = 1;
            submit_info.pCommandBuffers      = &fd->CommandBuffer;
            submit_info.signalSemaphoreCount = 1;
            submit_info.pSignalSemaphores    = &render_complete;

            vkEndCommandBuffer(fd->CommandBuffer);
            vkQueueSubmit(g_queue, 1, &submit_info, fd->Fence);
        }

        /**
         * @brief Present the rendered frame (flags a rebuild if the swapchain is stale).
         * @param wd ImGui Vulkan window data.
         */
        void frame_present(ImGui_ImplVulkanH_Window* wd)
        {
            if (g_swapChainRebuild)
            {
                return;
            }

            VkSemaphore render_complete =
                wd->FrameSemaphores[wd->SemaphoreIndex].RenderCompleteSemaphore;

            VkPresentInfoKHR info = {};

            info.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
            info.waitSemaphoreCount = 1;
            info.pWaitSemaphores    = &render_complete;
            info.swapchainCount     = 1;
            info.pSwapchains        = &wd->Swapchain;
            info.pImageIndices      = &wd->FrameIndex;

            const VkResult err = vkQueuePresentKHR(g_queue, &info);

            if (err == VK_ERROR_OUT_OF_DATE_KHR || err == VK_SUBOPTIMAL_KHR)
            {
                g_swapChainRebuild = true;
            }

            if (err == VK_ERROR_OUT_OF_DATE_KHR)
            {
                return;
            }

            wd->SemaphoreIndex = (wd->SemaphoreIndex + 1) % wd->SemaphoreCount;
        }

#ifdef _WIN32
        /**
         * @brief Window procedure that hides the OS title bar while keeping native
         *        resize, snap and shadow; everything else falls through to GLFW.
         *
         * The shape of this function is load-bearing for something it does not
         * mention: file drop. GLFW accepts a drop as WM_DROPFILES delivered to
         * its own window procedure, so any branch that returned without the tail
         * call below would silently stop folders being droppable. Two cases, a
         * default that breaks, and one unconditional chain — keep it that way.
         *
         * @param hwnd   Window handle.
         * @param msg    Message id.
         * @param wparam Message wparam.
         * @param lparam Message lparam.
         * @return The message result.
         */
        LRESULT CALLBACK envy_ast_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam,
                                               LPARAM lparam)
        {
            switch (msg)
            {
            case WM_NCCALCSIZE:
                if (wparam == TRUE)
                {
                    if (IsZoomed(hwnd))
                    {
                        /* Maximized: pin the client to the monitor work area so
                           the content fills it exactly and the taskbar stays. */
                        NCCALCSIZE_PARAMS* params =
                            reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
                        HMONITOR    monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                        MONITORINFO info    = { sizeof(info), {}, {}, 0 };

                        if (GetMonitorInfoW(monitor, &info))
                        {
                            params->rgrc[0] = info.rcWork;
                        }
                    }

                    /* Otherwise the client fills the whole window, so the title
                       bar is gone. */
                    return 0;
                }

                break;

            case WM_NCHITTEST:
            {
                RECT bounds;

                GetWindowRect(hwnd, &bounds);

                const int x      = GET_X_LPARAM(lparam) - bounds.left;
                const int y      = GET_Y_LPARAM(lparam) - bounds.top;
                const int width  = bounds.right - bounds.left;
                const int height = bounds.bottom - bounds.top;
                const int border = 6; /* resize-border thickness, in pixels */

                if (!IsZoomed(hwnd))
                {
                    /* Synthesize the native resize borders the frame removed. */
                    const bool left   = x < border;
                    const bool right  = x >= width - border;
                    const bool top    = y < border;
                    const bool bottom = y >= height - border;

                    if (top && left)
                    {
                        return HTTOPLEFT;
                    }

                    if (top && right)
                    {
                        return HTTOPRIGHT;
                    }

                    if (bottom && left)
                    {
                        return HTBOTTOMLEFT;
                    }

                    if (bottom && right)
                    {
                        return HTBOTTOMRIGHT;
                    }

                    if (left)
                    {
                        return HTLEFT;
                    }

                    if (right)
                    {
                        return HTRIGHT;
                    }

                    if (top)
                    {
                        return HTTOP;
                    }

                    if (bottom)
                    {
                        return HTBOTTOM;
                    }
                }

                if (y >= 0 && y < g_capHeight && x >= 0 && x < g_capDragRight)
                {
                    return HTCAPTION; /* drag strip -> native move and snap */
                }

                return HTCLIENT; /* buttons and body -> ImGui */
            }

            default:
                break;
            }

            return CallWindowProcW(g_glfwWndProc, hwnd, msg, wparam, lparam);
        }

        /**
         * @brief Install the custom-frame subclass, keeping the DWM shadow.
         * @param window The GLFW window to subclass.
         */
        void install_custom_frame(GLFWwindow* window)
        {
            HWND hwnd = glfwGetWin32Window(window);

            if (hwnd == nullptr)
            {
                return;
            }

            g_glfwWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
                hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(envy_ast_wnd_proc)));

            /* A 1px frame extension keeps the DWM drop shadow and rounded corners. */
            const MARGINS margins = { 0, 0, 0, 1 };

            DwmExtendFrameIntoClientArea(hwnd, &margins);

            /* Recompute the non-client area now that we own WM_NCCALCSIZE. */
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                             SWP_NOACTIVATE);
        }

#else
        /* Other platforms keep the window manager's own frame. */
        void install_custom_frame(GLFWwindow*)
        {
        }
#endif

        /**
         * @brief Give the window exactly this size, frame and all.
         *
         * GLFW turns a requested size into a window rectangle by adding the
         * native frame's borders and title bar, which install_custom_frame has
         * taken away: every request came out 16 x 39 px larger than asked at
         * 100 %, and a size asked for again on the next frame grew again. The
         * difference is read back and taken off, which keeps this GLFW's
         * business rather than a second copy of the frame arithmetic. The
         * window's size limits still apply to the result.
         *
         * @param window The GLFW window.
         * @param width  Wanted width, screen px.
         * @param height Wanted height, screen px.
         */
        void resize_exactly(GLFWwindow* window, int width, int height)
        {
            glfwSetWindowSize(window, width, height);

            int got_w = 0;
            int got_h = 0;

            glfwGetWindowSize(window, &got_w, &got_h);

            if ((got_w != width) || (got_h != height))
            {
                glfwSetWindowSize(window, width - (got_w - width), height - (got_h - height));
            }
        }

        /**
         * @brief Put the window exactly here.
         *
         * The same trap as resize_exactly, in position: GLFW places the client
         * area and works the window's corner out by taking the native frame
         * off, so the window landed 8 px left of and 31 px above the point
         * asked for — the project page opened with its caption past the top of
         * the screen — and a position read and set again crept by as much each
         * time. Read back and corrected the same way.
         *
         * @param window The GLFW window.
         * @param x      Wanted left edge, screen px.
         * @param y      Wanted top edge, screen px.
         */
        void move_exactly(GLFWwindow* window, int x, int y)
        {
            glfwSetWindowPos(window, x, y);

            int got_x = 0;
            int got_y = 0;

            glfwGetWindowPos(window, &got_x, &got_y);

            if ((got_x != x) || (got_y != y))
            {
                glfwSetWindowPos(window, x - (got_x - x), y - (got_y - y));
            }
        }

        /**
         * @brief GLFW drop callback: hand the paths to the window that owns them.
         *
         * The signature is GLFW's, spelled GLFW's way — int, not int32_t — per
         * the house rule that a third-party API is met on its own terms and
         * converted inside.
         *
         * @param window     The window dropped on.
         * @param path_count How many paths.
         * @param paths      The paths, UTF-8, valid only until this returns.
         */
        void on_paths_dropped(GLFWwindow* window, int path_count, const char* paths[])
        {
            Window* host = static_cast<Window*>(glfwGetWindowUserPointer(window));

            if (host == nullptr || path_count <= 0)
            {
                return;
            }

            std::vector<std::string> taken;

            taken.reserve(static_cast<std::size_t>(path_count));

            for (int32_t i = 0; i < static_cast<int32_t>(path_count); ++i)
            {
                /* GLFW converts each path with WideCharToMultiByte and hands
                   back NULL when that fails, without checking it itself — so a
                   path this machine cannot transcode arrives as a null pointer
                   in an array GLFW asserts only the outer pointer of. */
                if (paths[i] != nullptr)
                {
                    taken.emplace_back(paths[i]);
                }
            }

            host->RecordDropped(taken);
        }

        /**
         * @brief GLFW content-scale callback: the window moved to another monitor.
         * @param window The window.
         * @param xscale Horizontal content scale.
         * @param yscale Vertical content scale (unused; Windows reports them equal).
         */
        void on_content_scale(GLFWwindow* window, float xscale, float yscale)
        {
            (void)yscale;

            Window* host = static_cast<Window*>(glfwGetWindowUserPointer(window));

            if (host != nullptr)
            {
                host->ApplyDpi(xscale);
            }
        }

        /**
         * @brief GLFW scroll callback: Ctrl with the wheel zooms, anything else scrolls.
         *
         * Installed in place of the backend's own, which it calls for an ordinary
         * scroll, so a zoom never also scrolls whatever is under the pointer. A
         * touchpad's pinch arrives as Ctrl with the wheel and zooms the same way.
         *
         * @param window  The window.
         * @param xoffset Horizontal scroll.
         * @param yoffset Vertical scroll, in notches.
         */
        void on_scroll(GLFWwindow* window, double xoffset, double yoffset)
        {
            const bool ctrl = (glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS) ||
                              (glfwGetKey(window, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS);

            Window* host = static_cast<Window*>(glfwGetWindowUserPointer(window));

            if (ctrl && (host != nullptr))
            {
                host->StepZoom(static_cast<float>(yoffset));

                return;
            }

            ImGui_ImplGlfw_ScrollCallback(window, xoffset, yoffset);
        }

        /**
         * @brief GLFW cursor callback: the position, in the interface's units.
         *
         * Installed in place of the backend's own, which it reaches through
         * Window::MovedPointer once the zoom is divided out.
         *
         * @param window The window.
         * @param x      Client x, in screen pixels.
         * @param y      Client y, in screen pixels.
         */
        void on_cursor_pos(GLFWwindow* window, double x, double y)
        {
            Window* host = static_cast<Window*>(glfwGetWindowUserPointer(window));

            if (host != nullptr)
            {
                host->MovedPointer(x, y);

                return;
            }

            ImGui_ImplGlfw_CursorPosCallback(window, x, y);
        }
    } // namespace

    /* ---- StartupError ------------------------------------------------------ */

    StartupError::StartupError(StartupFault fault, const std::string& detail)
        : std::runtime_error(detail), stage(fault)
    {
    }

    /* ---- Window ------------------------------------------------------------ */

    Window::Window(const std::string& name, int width, int height)
    {
        glfwSetErrorCallback(glfw_error_callback);

        if (!glfwInit())
        {
            throw StartupError(StartupFault::WindowSystem,
                               g_glfwError.empty() ? "glfwInit failed" : g_glfwError);
        }

        try
        {
            /* volkInitialize only fails when vulkan-1.dll itself is absent. It
               succeeds on a machine that has the loader and no driver at all,
               which is why it is not the driver check — see the file comment. */
            if (volkInitialize() != VK_SUCCESS)
            {
                throw StartupError(StartupFault::NoVulkan,
                                   "Vulkan loader (vulkan-1.dll) not found, "
                                   "VK_ERROR_INITIALIZATION_FAILED (-3)");
            }

            glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API); /* Vulkan is driven here */
            glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);     /* reveal only when ready */
            glfwWindowHint(GLFW_DECORATED,
                           GLFW_TRUE); /* native frame; title bar hidden below */
            glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
            glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);

            /* The requested size is in logical pixels, so on a 150 % display the
               window GLFW creates is half as wide again. Clamp against the work
               area in the same units the work area is reported in — physical —
               or the first window on a high-DPI screen opens partly off it. */
            float monitor_x = 1.0f;
            float monitor_y = 1.0f;

            glfwGetMonitorContentScale(glfwGetPrimaryMonitor(), &monitor_x, &monitor_y);

            int work_x = 0;
            int work_y = 0;
            int work_w = 0;
            int work_h = 0;

            glfwGetMonitorWorkarea(glfwGetPrimaryMonitor(), &work_x, &work_y, &work_w, &work_h);

            const int margin   = 60;
            const int wanted_w = static_cast<int>(static_cast<float>(width) * monitor_x);
            const int wanted_h = static_cast<int>(static_cast<float>(height) * monitor_y);

            if (work_w > margin && wanted_w > work_w - margin)
            {
                width = static_cast<int>(static_cast<float>(work_w - margin) / monitor_x);
            }

            if (work_h > margin && wanted_h > work_h - margin)
            {
                height = static_cast<int>(static_cast<float>(work_h - margin) / monitor_y);
            }

            handle = glfwCreateWindow(width, height, name.c_str(), nullptr, nullptr);

            if (handle == nullptr)
            {
                throw StartupError(StartupFault::WindowSystem, g_glfwError.empty()
                                                                   ? "glfwCreateWindow failed"
                                                                   : g_glfwError);
            }

            glfwSetWindowUserPointer(handle, this);
            glfwSetDropCallback(handle, on_paths_dropped);
            glfwSetWindowContentScaleCallback(handle, on_content_scale);

            {
                int actual_w = 0;
                int actual_h = 0;

                glfwGetWindowSize(handle, &actual_w, &actual_h);

                /* **960 x 520 design pixels is the design's own stated minimum
                   for the project page**, and it is the page that needs it: the
                   bar carries the plan, the verdict, two buttons and the way to
                   the settings, and below this width that cluster runs off the
                   right edge — measured, with the gear the first thing to go.
                   The intake column is 760 wide and fits inside it comfortably.
                   In screen pixels at the monitor's scale, and never larger than
                   the window itself, so a small screen still works. */
                least_height = std::min(static_cast<int>(kLeastHeight * monitor_y), actual_h);

                glfwSetWindowSizeLimits(
                    handle, std::min(static_cast<int>(kLeastWidth * monitor_x), actual_w),
                    least_height, GLFW_DONT_CARE, GLFW_DONT_CARE);

                if (work_w > 0 && work_h > 0)
                {
                    glfwSetWindowPos(handle, work_x + ((work_w - actual_w) / 2),
                                     work_y + ((work_h - actual_h) / 2));
                }
            }

            install_custom_frame(handle);

            /* Read after the frame is replaced, not before: the client then
               covers what the title bar and borders did, and a size read earlier
               would be taken by FitHeight for one the reader chose. */
            glfwGetWindowSize(handle, &fitted_width, &fitted_tall);

            /* The first honest signal that this machine has no display driver:
               without one, neither VK_KHR_surface nor VK_KHR_win32_surface is
               registered and GLFW has nothing to require. */
            std::uint32_t ext_count = 0;
            const char**  exts      = glfwGetRequiredInstanceExtensions(&ext_count);

            if (exts == nullptr || ext_count == 0U)
            {
                throw StartupError(StartupFault::NoVulkan,
                                   "no Vulkan driver registered (surface extensions absent)");
            }

            setup_vulkan(exts, ext_count);

            VkSurfaceKHR surface = VK_NULL_HANDLE;

            require_vk(glfwCreateWindowSurface(g_instance, handle, g_allocator, &surface),
                       "glfwCreateWindowSurface", StartupFault::NoDevice);

            int fb_w = 0;
            int fb_h = 0;

            glfwGetFramebufferSize(handle, &fb_w, &fb_h);
            setup_vulkan_window(&g_windowData, surface, fb_w, fb_h);

            IMGUI_CHECKVERSION();
            ImGui::CreateContext();

            ImGuiIO& io = ImGui::GetIO();

            io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
            io.IniFilename = nullptr; /* no imgui.ini: the layout is computed */

            ApplyLayout();

            g_pristine      = ImGui::GetStyle();
            g_pristineTaken = true;

            SetTheme(true); /* dark by default */
            LoadFonts();

            /* The backend's helper rather than glfwGetWindowContentScale
               directly: it answers 1.0 on the platforms where the GLFW value is
               meaningless (Wayland reports none, and X11 reports a value that is
               not a per-window scale), which is what keeps this line correct on
               the Linux build Vulkan was chosen to leave open. */
#ifdef _WIN32
            ApplyDpi(ImGui_ImplGlfw_GetContentScaleForWindow(handle));
#else
            /* The backend's helper reads backend data that does not exist until
               InitForVulkan below; GLFW's own value is the X11 desktop scale. */
            float scale_x = 1.0f;
            float scale_y = 1.0f;

            glfwGetWindowContentScale(handle, &scale_x, &scale_y);
            ApplyDpi((scale_x > 0.0f) ? scale_x : 1.0f);
#endif

            ImGui_ImplGlfw_InitForVulkan(handle, true);

            /* After the backend has installed its callbacks, so this one replaces
               the backend's scroll callback rather than being chained in front of
               it -- which is what lets Ctrl with the wheel zoom without scrolling. */
            glfwSetScrollCallback(handle, on_scroll);
            glfwSetCursorPosCallback(handle, on_cursor_pos);

            ImGui_ImplVulkan_InitInfo init_info = {};

            init_info.ApiVersion                   = VK_API_VERSION_1_0;
            init_info.Instance                     = g_instance;
            init_info.PhysicalDevice               = g_physicalDevice;
            init_info.Device                       = g_device;
            init_info.QueueFamily                  = g_queueFamily;
            init_info.Queue                        = g_queue;
            init_info.PipelineCache                = g_pipelineCache;
            init_info.DescriptorPool               = g_descriptorPool;
            init_info.MinImageCount                = g_minImageCount;
            init_info.ImageCount                   = g_windowData.ImageCount;
            init_info.Allocator                    = g_allocator;
            init_info.PipelineInfoMain.RenderPass  = g_windowData.RenderPass;
            init_info.PipelineInfoMain.Subpass     = 0;
            init_info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
            init_info.CheckVkResultFn              = report_vk;
            ImGui_ImplVulkan_Init(&init_info);

            /* Not shown yet. The intake screen sizes the window to what it draws,
               and it can only measure that by drawing it; shown here, the window
               would open at the size asked for above and visibly jump a frame
               later. EndFrame shows it once the first frames have settled it. */
        }
        catch (...)
        {
            /* A constructor that throws leaves no object, so no destructor runs.
               Everything is torn down here instead, and the window goes away
               before the message box appears — one dialog, and no half-built
               window sitting behind it. */
            cleanup_vulkan_window();
            cleanup_vulkan();

            if (handle != nullptr)
            {
                glfwDestroyWindow(handle);
                handle = nullptr;
            }

            glfwTerminate();

            throw;
        }
    }

    Window::~Window()
    {
        if (g_device != VK_NULL_HANDLE)
        {
            vkDeviceWaitIdle(g_device);
        }

        ImGui_ImplVulkan_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();

        cleanup_vulkan_window();
        cleanup_vulkan();

        glfwDestroyWindow(handle);
        glfwTerminate();
    }

    bool Window::PumpMessages()
    {
        glfwPollEvents();

        if (glfwWindowShouldClose(handle))
        {
            return false;
        }

        /* Idle cheaply while minimized instead of spinning the render loop. */
        if (glfwGetWindowAttrib(handle, GLFW_ICONIFIED) != 0)
        {
            ImGui_ImplGlfw_Sleep(10);
        }

        return true;
    }

    void Window::BeginFrame()
    {
        /* Recreate the swapchain when the framebuffer size changed. */
        int fb_w = 0;
        int fb_h = 0;

        glfwGetFramebufferSize(handle, &fb_w, &fb_h);

        if (fb_w > 0 && fb_h > 0 &&
            (g_swapChainRebuild || g_windowData.Width != fb_w || g_windowData.Height != fb_h))
        {
            ImGui_ImplVulkan_SetMinImageCount(g_minImageCount);
            ImGui_ImplVulkanH_CreateOrResizeWindow(g_instance, g_physicalDevice, g_device,
                                                   &g_windowData, g_queueFamily, g_allocator,
                                                   fb_w, fb_h, g_minImageCount, 0);

            g_windowData.FrameIndex = 0;
            g_swapChainRebuild      = false;
        }

        /* Between frames, never inside one: a style and a font scale changed
           halfway through a frame would draw half of it at each size. */
        ApplyPendingZoom();

        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ApplyZoomToFrame();
        ImGui::NewFrame();
    }

    void Window::EndFrame()
    {
        ImGui::Render();

        ImDrawData* draw_data = ImGui::GetDrawData();

        if (draw_data->DisplaySize.x <= 0.0f || draw_data->DisplaySize.y <= 0.0f)
        {
            return; /* minimized: nothing to present */
        }

        ImGui_ImplVulkanH_Window* wd = &g_windowData;

        wd->ClearValue.color.float32[0] = g_clear[0] * g_clear[3];
        wd->ClearValue.color.float32[1] = g_clear[1] * g_clear[3];
        wd->ClearValue.color.float32[2] = g_clear[2] * g_clear[3];
        wd->ClearValue.color.float32[3] = g_clear[3];

        frame_render(wd, draw_data);
        frame_present(wd);

        /* Shown after the frames that measure the screen and the dialog that
           opens over it: the screen asks for its height on its first frame, and
           a dialog whose children size themselves to their content knows its
           own height a frame after that. */
        if (!revealed)
        {
            ++frames_drawn;

            if (frames_drawn >= kRevealFrames)
            {
                revealed = true;

                glfwShowWindow(handle);
            }
        }
    }

    void Window::FitHeight(float height)
    {
        if (!fitting || (height <= 0.0f) ||
            (glfwGetWindowAttrib(handle, GLFW_MAXIMIZED) != 0) ||
            (glfwGetWindowAttrib(handle, GLFW_ICONIFIED) != 0))
        {
            return;
        }

        int current_w = 0;
        int current_h = 0;

        glfwGetWindowSize(handle, &current_w, &current_h);

        /* A size this class did not set is the reader's — dragged, snapped, or
           changed by a move to a monitor of another scale — and from then on the
           window stays as they left it. */
        if ((current_w != fitted_width) || (current_h != fitted_tall))
        {
            fitting = false;

            return;
        }

        int work_x = 0;
        int work_y = 0;
        int work_w = 0;
        int work_h = 0;

        glfwGetMonitorWorkarea(glfwGetPrimaryMonitor(), &work_x, &work_y, &work_w, &work_h);

        /* The height is in the interface's units, and the zoom is what the
           frame is drawn at, so the window needs the height times the zoom. */
        int wanted = static_cast<int>(std::ceil(height * zoom));

        wanted = std::max(wanted, least_height);

        if (revealed)
        {
            wanted = std::max(wanted, current_h);
        }

        /* The margin Enlarge keeps, so the two never disagree about how much of
           the work area a window may take. */
        const int margin = 40;

        if (work_h > margin)
        {
            wanted = std::min(wanted, work_h - margin);
        }

        if (wanted == current_h)
        {
            return;
        }

        int at_x = 0;
        int at_y = 0;

        glfwGetWindowPos(handle, &at_x, &at_y);
        resize_exactly(handle, current_w, wanted);
        glfwGetWindowSize(handle, &current_w, &wanted);

        if ((work_w > 0) && (work_h > 0))
        {
            /* Still hidden: centred, exactly as creation centres it. Shown: the
               top stays where the reader sees it, and the window moves up only
               as far as it must to keep its foot on the work area. */
            if (!revealed)
            {
                at_y = work_y + ((work_h - wanted) / 2);
            }
            else if ((at_y + wanted) > (work_y + work_h))
            {
                at_y = std::max(work_y, work_y + work_h - wanted);
            }

            move_exactly(handle, at_x, at_y);
        }

        glfwGetWindowSize(handle, &fitted_width, &fitted_tall);
    }

    void Window::Minimize()
    {
        glfwIconifyWindow(handle);
    }

    void Window::Enlarge(int width, int height)
    {
        if (glfwGetWindowAttrib(handle, GLFW_MAXIMIZED))
        {
            return;
        }

        int current_w = 0;
        int current_h = 0;

        glfwGetWindowSize(handle, &current_w, &current_h);

        /* The same arithmetic as creation: the request is in logical pixels,
           the window and the work area are in physical ones. */
        float scale_x = 1.0f;
        float scale_y = 1.0f;

        glfwGetMonitorContentScale(glfwGetPrimaryMonitor(), &scale_x, &scale_y);

        int work_x = 0;
        int work_y = 0;
        int work_w = 0;
        int work_h = 0;

        glfwGetMonitorWorkarea(glfwGetPrimaryMonitor(), &work_x, &work_y, &work_w, &work_h);

        const int margin = 40;

        int wanted_w =
            std::max(current_w, static_cast<int>(static_cast<float>(width) * scale_x));
        int wanted_h =
            std::max(current_h, static_cast<int>(static_cast<float>(height) * scale_y));

        if (work_w > margin)
        {
            wanted_w = std::min(wanted_w, work_w - margin);
        }

        if (work_h > margin)
        {
            wanted_h = std::min(wanted_h, work_h - margin);
        }

        if ((wanted_w == current_w) && (wanted_h == current_h))
        {
            return;
        }

        resize_exactly(handle, wanted_w, wanted_h);

        if ((work_w > 0) && (work_h > 0))
        {
            move_exactly(handle, work_x + ((work_w - wanted_w) / 2),
                         work_y + ((work_h - wanted_h) / 2));
        }

        /* Set by this class, so FitHeight does not take it for the reader's. */
        glfwGetWindowSize(handle, &fitted_width, &fitted_tall);
    }

    void Window::ToggleMaximize()
    {
        if (glfwGetWindowAttrib(handle, GLFW_MAXIMIZED))
        {
            glfwRestoreWindow(handle);
        }
        else
        {
            glfwMaximizeWindow(handle); /* GLFW clamps to the work area */
        }
    }

    bool Window::IsMaximized() const
    {
        return glfwGetWindowAttrib(handle, GLFW_MAXIMIZED) != 0;
    }

    void Window::RequestClose()
    {
        glfwSetWindowShouldClose(handle, GLFW_TRUE);
    }

    void Window::SetCaptionDrag(int caption_height, int drag_right)
    {
        /* Given in the interface's units; the hit test is in screen pixels. */
        g_capHeight    = static_cast<int>(static_cast<float>(caption_height) * zoom);
        g_capDragRight = static_cast<int>(static_cast<float>(drag_right) * zoom);
    }

    void Window::RecordDropped(const std::vector<std::string>& paths)
    {
        dropped.insert(dropped.end(), paths.begin(), paths.end());
    }

    std::vector<std::string> Window::TakeDropped()
    {
        std::vector<std::string> taken;

        taken.swap(dropped);

        return taken;
    }

    void Window::ApplyDpi(float scale)
    {
        if (!g_pristineTaken || scale <= 0.0f)
        {
            return;
        }

        /* ENVY_AST_UI_SCALE=<factor> overrides what the monitor reports, in the
           same family as ENVY_AST_UI_PROBE and answering the same kind of
           question from outside the process. A capture cannot be made larger
           than the screen -- Windows caps a window's track size to the primary
           monitor, measured -- so the only way to photograph this interface at
           a higher resolution is to have it DRAW larger. That is worth having
           because ImGui 1.92 BAKES glyphs at the resolved size: what comes out
           is rendered at that scale, not a 1x render enlarged afterwards.

           Read once. The value cannot change while the process runs, and the
           monitor callback must not be able to undo it by moving the window to
           another screen. */
        static bool  override_read  = false;
        static float override_scale = 0.0F;

        if (!override_read)
        {
            override_read = true;

            const std::string asked = Platform::Environment("ENVY_AST_UI_SCALE");

            if (!asked.empty())
            {
                override_scale = std::strtof(asked.c_str(), nullptr);
            }
        }

        if (override_scale > 0.0F)
        {
            scale = override_scale;
        }

        dpi_scale = scale;

        ApplyScale();
    }

    void Window::StepZoom(float steps)
    {
        zoom_steps += steps;
        zoom_asked_at = ImGui::GetTime();
    }

    void Window::ResetZoom()
    {
        zoom_reset    = true;
        zoom_steps    = 0.0f;
        zoom_asked_at = ImGui::GetTime();
    }

    void Window::ApplyPendingZoom()
    {
        if (!zoom_reset && (zoom_steps == 0.0f))
        {
            return;
        }

        float wanted = zoom_reset ? 1.0f : zoom + (zoom_steps * kZoomStep);

        zoom_reset = false;
        zoom_steps = 0.0f;

        /* Snapped to whole percentages. A tenth is not a float, so stepping down
           from 130 % would otherwise arrive at 119.99999 % -- shown as 120 and
           never equal to it -- and the design's own 100 % would be reachable only
           by the reset. */
        wanted = std::round(std::clamp(wanted, kZoomMin, ZoomLimit()) * 100.0f) / 100.0f;

        if (wanted == zoom)
        {
            return;
        }

        zoom = wanted;
    }

    void Window::ApplyZoomToFrame()
    {
        if (zoom == 1.0f)
        {
            return;
        }

        /* The zoom is a property of the frame, not of the layout: the interface
           is given a canvas smaller by the zoom and lays itself out there, and
           the renderer draws that canvas at the zoom. Every width, gap and font
           grows together -- including the hundreds a screen writes inline --
           and a screen that holds together in a small window holds together
           zoomed. Dear ImGui bakes its glyphs at the framebuffer scale, so the
           text is rasterized at the size it is shown rather than enlarged. */
        ImGuiIO& io = ImGui::GetIO();

        io.DisplaySize = ImVec2(io.DisplaySize.x / zoom, io.DisplaySize.y / zoom);
        io.DisplayFramebufferScale =
            ImVec2(io.DisplayFramebufferScale.x * zoom, io.DisplayFramebufferScale.y * zoom);

        /* The backend reads the pointer itself while the window has focus and
           the pointer is outside it -- a drag carried past the edge -- and in
           screen pixels. A position given after it is the frame's last, so it
           is the one that counts. */
        if ((glfwGetWindowAttrib(handle, GLFW_FOCUSED) != 0) &&
            (glfwGetWindowAttrib(handle, GLFW_HOVERED) == 0))
        {
            double x = 0.0;
            double y = 0.0;

            glfwGetCursorPos(handle, &x, &y);
            io.AddMousePosEvent(static_cast<float>(x / zoom), static_cast<float>(y / zoom));
        }
    }

    void Window::MovedPointer(double x, double y)
    {
        ImGui_ImplGlfw_CursorPosCallback(handle, x / zoom, y / zoom);
    }

    float Window::ZoomLimit() const
    {
        int work_x = 0;
        int work_y = 0;
        int work_w = 0;
        int work_h = 0;

        glfwGetMonitorWorkarea(glfwGetPrimaryMonitor(), &work_x, &work_y, &work_w, &work_h);

        if ((work_w <= 0) || (work_h <= 0) || (dpi_scale <= 0.0f))
        {
            return kZoomMax;
        }

        /* Measured against the work area rather than the window, so the limit
           is the same however the window happens to be sized: it is the zoom
           at which a maximized window still holds the design's smallest page. */
        const float fit = std::min(static_cast<float>(work_w) / (kLeastWidth * dpi_scale),
                                   static_cast<float>(work_h) / (kLeastHeight * dpi_scale));

        return std::clamp(std::floor(fit * 100.0f) / 100.0f, 1.0f, kZoomMax);
    }

    void Window::ApplyScale()
    {
        if (!g_pristineTaken)
        {
            return;
        }

        const float scale = Scale();

        ImGuiStyle& live = ImGui::GetStyle();

        /* ScaleAllSizes multiplies in place and touches size fields ApplyLayout
           never sets, so applying it twice to a live style compounds — the
           symptom is padding that grows a little every time the window is
           dragged to another monitor. Every scale is applied to the pristine
           copy instead; only the colours, which the theme owns, are carried
           across. */
        ImVec4 colours[ImGuiCol_COUNT];

        std::memcpy(colours, live.Colors, sizeof(colours));
        live = g_pristine;
        std::memcpy(live.Colors, colours, sizeof(colours));

        live.ScaleAllSizes(scale);

        /* Fonts are NOT scaled by ScaleAllSizes. In 1.92 the drawn height is
           FontSizeBase * FontScaleMain * FontScaleDpi, and glyphs are baked on
           demand — so changing this re-bakes and needs no atlas rebuild and no
           device object recreated. */
        live.FontSizeBase = kBodySize;
        live.FontScaleDpi = scale;
    }

    void Window::LoadFonts()
    {
        ImGuiIO& io = ImGui::GetIO();

        /* Read from the system font directory; never copy a face into the
           package. These are licensed for use by software on the machine they
           are installed on, not for redistribution — see Platform::FontDir. */
        const std::filesystem::path fonts = Platform::FontDir();

        /* Segoe UI first, then the two faces that have shipped with Windows
           since long before it. All three carry Cyrillic; the built-in ImGui
           font does not, which is what makes this a fallback chain rather than
           a preference. Segoe UI Variable is deliberately absent: ImGui
           rasterizes with stb_truetype, which has no variable-font support. */
#ifdef _WIN32
        const char* const ui_faces[]   = { "segoeui.ttf", "tahoma.ttf", "arial.ttf" };
        const char* const bold_face    = "segoeuib.ttf";
        const char* const mono_face    = "consola.ttf";
        const char* const icon_faces[] = { "SegoeIcons.ttf", "segmdl2.ttf" };
#else
        /* DejaVu carries Cyrillic and is on nearly every Linux desktop. */
        const char* const ui_faces[]   = { "DejaVuSans.ttf" };
        const char* const bold_face    = "DejaVuSans-Bold.ttf";
        const char* const mono_face    = "DejaVuSansMono.ttf";
        const char* const icon_faces[] = { "" };
#endif

        std::filesystem::path candidate;
        ImFontConfig          config;

        /* stb_truetype draws a 14-to-16 px face thin and grey against a dark
           ground — the coverage of a one-pixel stem lands at half intensity —
           where DirectWrite, which the design was viewed through, hints it to
           full pixels. ImGui's own answer is to brighten the rasterizer's
           output ("a good workaround to make small fonts more readable", its
           words), and 3× horizontal oversampling so that fractional positions
           do not smear a stem across two half-lit columns. One config object,
           reused, so every face below gets the same treatment. */
        config.RasterizerMultiply = 1.35f;
        config.OversampleH        = 3;
        config.OversampleV        = 2;

        if (!fonts.empty())
        {
            for (const char* face : ui_faces)
            {
                candidate = fonts / face;

                if (!std::filesystem::exists(candidate))
                {
                    continue;
                }

                /* 0.0f, not a size: in 1.92 a font follows style.FontSizeBase
                   and is baked at whatever size it is pushed at.

                   The return value is checked, and NoLoadError set, because
                   exists() answers a different question from "can be parsed":
                   a font file that is present and unreadable otherwise trips an
                   assert that is compiled out of this build, leaving a null
                   font and no fallback. */
                config.Flags = ImFontFlags_NoLoadError;

                font_body = io.Fonts->AddFontFromFileTTF(Platform::ToUtf8(candidate).c_str(),
                                                         0.0f, &config);

                if (font_body != nullptr)
                {
                    break;
                }
            }
        }

        if (font_body == nullptr)
        {
            /* The scalable built-in face — Latin-1 only, so every Russian
               string would be replacement boxes. Said out loud rather than
               left to be discovered: see Window::FontsAreDegraded. */
            font_body      = io.Fonts->AddFontDefaultVector();
            degraded_fonts = true;
        }

        font_head = font_body;
        font_mono = font_body;

        if (!fonts.empty() && !degraded_fonts)
        {
            /* The bold cut for headings — the caption and the project's name.
               Weight is what tells a heading from a line of body text at a
               glance; size alone reads as the same face, larger. Segoe UI Bold
               ships beside the regular cut on every Windows since Vista, and
               when it is missing the regular face stands in unannounced. */
            candidate = fonts / bold_face;

            if (std::filesystem::exists(candidate))
            {
                config.Flags = ImFontFlags_NoLoadError;

                ImFont* head = io.Fonts->AddFontFromFileTTF(Platform::ToUtf8(candidate).c_str(),
                                                            0.0f, &config);

                if (head != nullptr)
                {
                    font_head = head;
                }
            }
        }

        if (!fonts.empty())
        {
            /* Consolas, and not CascadiaCode.ttf: the latter ships with Windows
               Terminal rather than with Windows, so a copy in the font
               directory is a leftover that a reinstall removes. */
            candidate = fonts / mono_face;

            if (std::filesystem::exists(candidate))
            {
                config.Flags = ImFontFlags_NoLoadError;

                ImFont* mono = io.Fonts->AddFontFromFileTTF(Platform::ToUtf8(candidate).c_str(),
                                                            0.0f, &config);

                if (mono != nullptr)
                {
                    font_mono = mono;
                }
            }

            /* The system's own icon font, for the few controls an icon says
               better than a word: Segoe Fluent Icons on Windows 11, Segoe MDL2
               Assets on Windows 10. Loaded at size zero like the faces above and
               baked only for the glyphs drawn, so its several hundred icons cost
               nothing until one is used. Neither present, and a control draws
               its own glyph. */
            for (const char* face : icon_faces)
            {
                if (face[0] == '\0')
                {
                    continue;
                }

                candidate = fonts / face;

                if (!std::filesystem::exists(candidate))
                {
                    continue;
                }

                config.Flags = ImFontFlags_NoLoadError;

                font_icon = io.Fonts->AddFontFromFileTTF(Platform::ToUtf8(candidate).c_str(),
                                                         0.0f, &config);

                if (font_icon != nullptr)
                {
                    break;
                }
            }
        }
    }

    void Window::ApplyLayout()
    {
        ImGuiStyle& style = ImGui::GetStyle();

        /* Flat: no borders anywhere, one radius family, generous spacing. Every
           value is unscaled; ApplyDpi multiplies them for the monitor in use. */
        style.WindowBorderSize  = 0.0f;
        style.ChildBorderSize   = 0.0f;
        style.FrameBorderSize   = 0.0f;
        style.PopupBorderSize   = 0.0f;
        style.TabBorderSize     = 0.0f;
        style.WindowRounding    = 0.0f;
        style.ChildRounding     = 10.0f;
        style.FrameRounding     = 6.0f;
        style.GrabRounding      = 6.0f;
        style.PopupRounding     = 8.0f;
        style.TabRounding       = 6.0f;
        style.ScrollbarRounding = 6.0f;
        style.ScrollbarSize     = 11.0f;
        style.WindowPadding     = ImVec2(14.0f, 12.0f);
        style.FramePadding      = ImVec2(10.0f, 6.0f);
        style.ItemSpacing       = ImVec2(9.0f, 7.0f);
        style.ItemInnerSpacing  = ImVec2(7.0f, 5.0f);
        style.CellPadding       = ImVec2(8.0f, 5.0f);
        style.FontSizeBase      = kBodySize;
    }

    void Window::SetTheme(bool dark)
    {
        dark_theme = dark;

        ImVec4* c = ImGui::GetStyle().Colors;

        if (dark)
        {
            /* Neutral cool-grey dark theme. Chrome is monochrome on purpose: a
               coloured accent here would compete with the fills that carry a
               MISRA category. Emphasis is an inverted surface instead. */
            c[ImGuiCol_WindowBg]             = ImVec4(0.098f, 0.106f, 0.118f, 1.00f);
            c[ImGuiCol_ChildBg]              = ImVec4(0.133f, 0.141f, 0.157f, 1.00f);
            c[ImGuiCol_PopupBg]              = ImVec4(0.133f, 0.141f, 0.157f, 1.00f);
            c[ImGuiCol_Text]                 = ImVec4(0.898f, 0.906f, 0.922f, 1.00f);
            c[ImGuiCol_TextDisabled]         = ImVec4(0.463f, 0.478f, 0.510f, 1.00f);
            c[ImGuiCol_Border]               = ImVec4(0.196f, 0.208f, 0.227f, 1.00f);
            c[ImGuiCol_BorderShadow]         = ImVec4(0.000f, 0.000f, 0.000f, 0.00f);
            c[ImGuiCol_FrameBg]              = ImVec4(0.173f, 0.184f, 0.204f, 1.00f);
            c[ImGuiCol_FrameBgHovered]       = ImVec4(0.208f, 0.220f, 0.243f, 1.00f);
            c[ImGuiCol_FrameBgActive]        = ImVec4(0.235f, 0.251f, 0.275f, 1.00f);
            c[ImGuiCol_TitleBg]              = ImVec4(0.133f, 0.141f, 0.157f, 1.00f);
            c[ImGuiCol_TitleBgActive]        = ImVec4(0.133f, 0.141f, 0.157f, 1.00f);
            c[ImGuiCol_TitleBgCollapsed]     = ImVec4(0.133f, 0.141f, 0.157f, 1.00f);
            c[ImGuiCol_MenuBarBg]            = ImVec4(0.133f, 0.141f, 0.157f, 1.00f);
            c[ImGuiCol_Button]               = ImVec4(0.192f, 0.204f, 0.227f, 1.00f);
            c[ImGuiCol_ButtonHovered]        = ImVec4(0.239f, 0.255f, 0.282f, 1.00f);
            c[ImGuiCol_ButtonActive]         = ImVec4(0.282f, 0.298f, 0.329f, 1.00f);
            c[ImGuiCol_Header]               = ImVec4(0.192f, 0.204f, 0.227f, 1.00f);
            c[ImGuiCol_HeaderHovered]        = ImVec4(0.239f, 0.255f, 0.282f, 1.00f);
            c[ImGuiCol_HeaderActive]         = ImVec4(0.282f, 0.298f, 0.329f, 1.00f);
            c[ImGuiCol_Separator]            = ImVec4(0.196f, 0.208f, 0.227f, 1.00f);
            c[ImGuiCol_SeparatorHovered]     = ImVec4(0.282f, 0.298f, 0.329f, 1.00f);
            c[ImGuiCol_SeparatorActive]      = ImVec4(0.329f, 0.349f, 0.384f, 1.00f);
            c[ImGuiCol_CheckMark]            = ImVec4(0.086f, 0.098f, 0.118f, 1.00f);
            c[ImGuiCol_CheckboxSelectedBg]   = ImVec4(0.847f, 0.871f, 0.910f, 1.00f);
            c[ImGuiCol_SliderGrab]           = ImVec4(0.792f, 0.816f, 0.855f, 1.00f);
            c[ImGuiCol_SliderGrabActive]     = ImVec4(0.878f, 0.898f, 0.929f, 1.00f);
            c[ImGuiCol_ScrollbarBg]          = ImVec4(0.098f, 0.106f, 0.118f, 0.00f);
            c[ImGuiCol_ScrollbarGrab]        = ImVec4(0.239f, 0.255f, 0.282f, 1.00f);
            c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.282f, 0.298f, 0.329f, 1.00f);
            c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.329f, 0.349f, 0.384f, 1.00f);
            c[ImGuiCol_TextSelectedBg]       = ImVec4(0.792f, 0.816f, 0.855f, 0.30f);
            c[ImGuiCol_Tab]                  = ImVec4(0.133f, 0.141f, 0.157f, 1.00f);
            c[ImGuiCol_TabHovered]           = ImVec4(0.239f, 0.255f, 0.282f, 1.00f);
            c[ImGuiCol_TabSelected]          = ImVec4(0.192f, 0.204f, 0.227f, 1.00f);
            c[ImGuiCol_TabSelectedOverline]  = ImVec4(0.847f, 0.871f, 0.910f, 1.00f);
            c[ImGuiCol_TabDimmed]            = ImVec4(0.122f, 0.129f, 0.145f, 1.00f);
            c[ImGuiCol_TabDimmedSelected]    = ImVec4(0.173f, 0.184f, 0.204f, 1.00f);
            c[ImGuiCol_TableHeaderBg]        = ImVec4(0.173f, 0.184f, 0.204f, 1.00f);
            c[ImGuiCol_TableBorderStrong]    = ImVec4(0.196f, 0.208f, 0.227f, 1.00f);
            c[ImGuiCol_TableBorderLight]     = ImVec4(0.173f, 0.184f, 0.204f, 1.00f);
            c[ImGuiCol_TableRowBg]           = ImVec4(0.000f, 0.000f, 0.000f, 0.00f);
            c[ImGuiCol_TableRowBgAlt]        = ImVec4(1.000f, 1.000f, 1.000f, 0.02f);
            c[ImGuiCol_PlotHistogram]        = ImVec4(0.792f, 0.816f, 0.855f, 1.00f);
            c[ImGuiCol_PlotHistogramHovered] = ImVec4(0.878f, 0.898f, 0.929f, 1.00f);
            c[ImGuiCol_ResizeGrip]           = ImVec4(0.196f, 0.208f, 0.227f, 0.55f);
            c[ImGuiCol_ResizeGripHovered]    = ImVec4(0.792f, 0.816f, 0.855f, 0.70f);
            c[ImGuiCol_ResizeGripActive]     = ImVec4(0.792f, 0.816f, 0.855f, 0.95f);
            /* Heavier than a scrim usually is, and deliberately. A modal here
               asks a compliance question — which standard, which plan, withdraw
               this guideline — and the page behind it is a wall of findings that
               competes for the eye. Dear ImGui cannot blur what is behind a
               window (it has no post-processing stage and no copy of the frame),
               so depth is bought with opacity instead. */
            c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.000f, 0.000f, 0.000f, 0.72f);
            /* The caret is the text's own colour. Set in both themes because
               neither inherits it: Dear ImGui's default is its dark style's,
               which left a white caret on the light theme's white field. */
            c[ImGuiCol_InputTextCursor] = c[ImGuiCol_Text];

            g_clear[0] = 0.098f;
            g_clear[1] = 0.106f;
            g_clear[2] = 0.118f;
            g_clear[3] = 1.0f;
        }
        else
        {
            c[ImGuiCol_WindowBg]             = ImVec4(0.945f, 0.949f, 0.961f, 1.00f);
            c[ImGuiCol_ChildBg]              = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
            c[ImGuiCol_PopupBg]              = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
            c[ImGuiCol_Text]                 = ImVec4(0.118f, 0.129f, 0.149f, 1.00f);
            c[ImGuiCol_TextDisabled]         = ImVec4(0.510f, 0.537f, 0.584f, 1.00f);
            c[ImGuiCol_Border]               = ImVec4(0.875f, 0.886f, 0.906f, 1.00f);
            c[ImGuiCol_BorderShadow]         = ImVec4(0.000f, 0.000f, 0.000f, 0.00f);
            c[ImGuiCol_FrameBg]              = ImVec4(0.925f, 0.933f, 0.949f, 1.00f);
            c[ImGuiCol_FrameBgHovered]       = ImVec4(0.890f, 0.906f, 0.929f, 1.00f);
            c[ImGuiCol_FrameBgActive]        = ImVec4(0.859f, 0.878f, 0.910f, 1.00f);
            c[ImGuiCol_TitleBg]              = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
            c[ImGuiCol_TitleBgActive]        = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
            c[ImGuiCol_TitleBgCollapsed]     = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
            c[ImGuiCol_MenuBarBg]            = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
            c[ImGuiCol_Button]               = ImVec4(0.910f, 0.922f, 0.941f, 1.00f);
            c[ImGuiCol_ButtonHovered]        = ImVec4(0.855f, 0.871f, 0.902f, 1.00f);
            c[ImGuiCol_ButtonActive]         = ImVec4(0.792f, 0.820f, 0.863f, 1.00f);
            c[ImGuiCol_Header]               = ImVec4(0.910f, 0.922f, 0.941f, 1.00f);
            c[ImGuiCol_HeaderHovered]        = ImVec4(0.855f, 0.871f, 0.902f, 1.00f);
            c[ImGuiCol_HeaderActive]         = ImVec4(0.792f, 0.820f, 0.863f, 1.00f);
            c[ImGuiCol_Separator]            = ImVec4(0.875f, 0.886f, 0.906f, 1.00f);
            c[ImGuiCol_SeparatorHovered]     = ImVec4(0.792f, 0.820f, 0.863f, 1.00f);
            c[ImGuiCol_SeparatorActive]      = ImVec4(0.698f, 0.737f, 0.796f, 1.00f);
            c[ImGuiCol_CheckMark]            = ImVec4(0.965f, 0.973f, 0.984f, 1.00f);
            c[ImGuiCol_CheckboxSelectedBg]   = ImVec4(0.180f, 0.208f, 0.251f, 1.00f);
            c[ImGuiCol_SliderGrab]           = ImVec4(0.290f, 0.318f, 0.365f, 1.00f);
            c[ImGuiCol_SliderGrabActive]     = ImVec4(0.180f, 0.208f, 0.251f, 1.00f);
            c[ImGuiCol_ScrollbarBg]          = ImVec4(0.945f, 0.949f, 0.961f, 0.00f);
            c[ImGuiCol_ScrollbarGrab]        = ImVec4(0.808f, 0.824f, 0.851f, 1.00f);
            c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.745f, 0.765f, 0.804f, 1.00f);
            c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.690f, 0.714f, 0.761f, 1.00f);
            c[ImGuiCol_TextSelectedBg]       = ImVec4(0.290f, 0.318f, 0.365f, 0.22f);
            c[ImGuiCol_Tab]                  = ImVec4(0.925f, 0.933f, 0.949f, 1.00f);
            c[ImGuiCol_TabHovered]           = ImVec4(0.855f, 0.871f, 0.902f, 1.00f);
            c[ImGuiCol_TabSelected]          = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
            c[ImGuiCol_TabSelectedOverline]  = ImVec4(0.180f, 0.208f, 0.251f, 1.00f);
            c[ImGuiCol_TabDimmed]            = ImVec4(0.925f, 0.933f, 0.949f, 1.00f);
            c[ImGuiCol_TabDimmedSelected]    = ImVec4(0.965f, 0.969f, 0.976f, 1.00f);
            c[ImGuiCol_TableHeaderBg]        = ImVec4(0.925f, 0.933f, 0.949f, 1.00f);
            c[ImGuiCol_TableBorderStrong]    = ImVec4(0.875f, 0.886f, 0.906f, 1.00f);
            c[ImGuiCol_TableBorderLight]     = ImVec4(0.925f, 0.933f, 0.949f, 1.00f);
            c[ImGuiCol_TableRowBg]           = ImVec4(0.000f, 0.000f, 0.000f, 0.00f);
            c[ImGuiCol_TableRowBgAlt]        = ImVec4(0.000f, 0.000f, 0.000f, 0.02f);
            c[ImGuiCol_PlotHistogram]        = ImVec4(0.290f, 0.318f, 0.365f, 1.00f);
            c[ImGuiCol_PlotHistogramHovered] = ImVec4(0.180f, 0.208f, 0.251f, 1.00f);
            c[ImGuiCol_ResizeGrip]           = ImVec4(0.745f, 0.765f, 0.804f, 0.55f);
            c[ImGuiCol_ResizeGripHovered]    = ImVec4(0.290f, 0.318f, 0.365f, 0.70f);
            c[ImGuiCol_ResizeGripActive]     = ImVec4(0.290f, 0.318f, 0.365f, 0.95f);
            /* The light theme dims toward its own grey rather than toward
               black, so the page behind reads as set back rather than as
               switched off. Same reasoning as the dark one above. */
            c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.180f, 0.196f, 0.224f, 0.55f);
            c[ImGuiCol_InputTextCursor]  = c[ImGuiCol_Text];

            g_clear[0] = 0.945f;
            g_clear[1] = 0.949f;
            g_clear[2] = 0.961f;
            g_clear[3] = 1.0f;
        }
    }
} // namespace envy_ast::ui
