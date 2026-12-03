#include "pch.h"
#include "menu_overlay_base.h"
#include "menu_overlay_vk.h"

#include <Util.h>
#include <Config.h>
#include <SysUtils.h>

#include <imgui/imgui_impl_vulkan.h>
#include <imgui/imgui_impl_win32.h>

// Vulkan overlay code adopted from here:
// https://gist.github.com/mem99/0ec31ca302927457f86b1d6756aaa8c4
// Need to check resize & recreate fixes

static bool _vulkanObjectsCreated = false;
static std::mutex _vkPresentMutex;
static VkSwapchainKHR _menuSwapchain = VK_NULL_HANDLE;
struct PendingMenuChain
{
    VkDevice device{};
    VkPhysicalDevice physical{};
    VkInstance instance{};
    HWND window{};
    VkSwapchainKHR chain{};
    VkSwapchainCreateInfoKHR description{};
};
static PendingMenuChain pendingMenu;
static bool ownerAbandoned = false;
static bool ReleaseVulkanObjects();

// imgui stuff
struct ImGui_ImplVulkan_InitInfo _ImVulkan_Info = {};
static std::vector<ImGui_ImplVulkanH_Frame> _ImVulkan_Frames;
static std::vector<VkSemaphore> _ImVulkan_Semaphores;
static std::vector<VkPipelineStageFlags> menuWaitStages;
static VkRenderPass _vkRenderPass = VK_NULL_HANDLE;
static uint32_t _scImageCount;

// ImGui's renderer backend is the Vulkan one. Not a given: with the frame-generation bridge (native/VkPresentBridge.h)
// the menu moves to the D3D12 swapchain and its backend, and when the game then makes a swapchain the bridge does not
// take, ImGui_ImplVulkan_Shutdown with no Vulkan backend reads through a null pointer (RDR2, FG only).
static bool VulkanBackendIsUp()
{
    if (ImGui::GetCurrentContext() == nullptr)
        return false;

    const ImGuiIO& io = ImGui::GetIO();
    return io.BackendRendererUserData != nullptr && io.BackendRendererName != nullptr &&
           strcmp(io.BackendRendererName, "imgui_impl_vulkan") == 0;
}

static void SetVkObjectName(VkDevice device, VkInstance instance, VkObjectType objectType, uint64_t objectHandle,
                            const char* name)
{
    static PFN_vkSetDebugUtilsObjectNameEXT vkSetDebugUtilsObjectNameEXT = nullptr;

    if (vkSetDebugUtilsObjectNameEXT == nullptr)
        vkSetDebugUtilsObjectNameEXT = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
            vkGetInstanceProcAddr(instance, "vkSetDebugUtilsObjectNameEXT"));

    VkDebugUtilsObjectNameInfoEXT info {};
    info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
    info.objectType = objectType;
    info.objectHandle = objectHandle;
    info.pObjectName = name;

    vkSetDebugUtilsObjectNameEXT(device, &info);
}

static void CreateVulkanObjects(VkDevice device, VkPhysicalDevice pd, VkInstance instance, HWND hwnd,
                                const VkSwapchainCreateInfoKHR* pCreateInfo, VkSwapchainKHR* pSwapchain,
                                VkQueue queue, uint32_t queueFamily)
{
    LOG_FUNC();

    if (device == VK_NULL_HANDLE || pCreateInfo == nullptr || !pSwapchain || *pSwapchain == VK_NULL_HANDLE)
    {
        LOG_WARN(
            "device({0:X}) == VK_NULL_HANDLE || pCreateInfo({1:X}) == nullptr || *pSwapchain({2:X}) == VK_NULL_HANDLE",
            (UINT64) device, (UINT64) pCreateInfo, pSwapchain ? (UINT64)*pSwapchain : 0);
        return;
    }

    if (ImGui::GetCurrentContext() && ImGui::GetIO().BackendRendererUserData && !VulkanBackendIsUp()) return;

    // Initialize ImGui
    if (!MenuOverlayBase::IsInited() || MenuOverlayBase::Handle() != hwnd)
    {
        if (MenuOverlayBase::IsInited())
            MenuOverlayBase::Shutdown();

        LOG_DEBUG("MenuOverlayBase::Init");
        MenuOverlayBase::Init(hwnd, false);
    }

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize.x = static_cast<float>(pCreateInfo->imageExtent.width);
    io.DisplaySize.y = static_cast<float>(pCreateInfo->imageExtent.height);

    VkResult result;

    // Get swapchain image count.
    result = vkGetSwapchainImagesKHR(device, *pSwapchain, &_scImageCount, NULL);
    if (result != VK_SUCCESS)
    {
        LOG_ERROR("vkGetSwapchainImagesKHR error: {0:X}", (UINT) result);
        return;
    }

    if (_scImageCount < 2) return;
    std::vector<VkImage> images(_scImageCount);
    result = vkGetSwapchainImagesKHR(device, *pSwapchain, &_scImageCount, images.data());
    if (result != VK_SUCCESS)
    {
        LOG_ERROR("vkGetSwapchainImagesKHR error: {0:X}", (UINT) result);
        return;
    }

    // Alloc ImGui frame structure/semaphores for every image.
    // For convenience, I am using ImGui_ImplVulkanH_Frame in imgui_impl_vulkan.h
    _ImVulkan_Frames.resize(_scImageCount);
    _ImVulkan_Semaphores.resize(_scImageCount);
    _ImVulkan_Info.Device = device;
    _menuSwapchain = *pSwapchain;

    // Create the render pool
    {
        VkDescriptorPoolSize sampler_pool_size = {};
        sampler_pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        sampler_pool_size.descriptorCount = 128; // fonts + user preview textures (ImGui 1.92)

        VkDescriptorPoolCreateInfo desc_pool_info = {};
        desc_pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        desc_pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        desc_pool_info.maxSets = 128;
        desc_pool_info.poolSizeCount = 1;
        desc_pool_info.pPoolSizes = &sampler_pool_size;

        result = vkCreateDescriptorPool(device, &desc_pool_info, NULL, &_ImVulkan_Info.DescriptorPool);
        if (result != VK_SUCCESS)
        {
            _ImVulkan_Info.DescriptorPool = VK_NULL_HANDLE;
            LOG_ERROR("vkCreateDescriptorPool error: {0:X}", (UINT) result);
            return;
        }
    }

    // Create the render pass
    {
        VkAttachmentDescription attachment_desc = {};

        attachment_desc.format = pCreateInfo->imageFormat;
        attachment_desc.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment_desc.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        attachment_desc.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment_desc.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment_desc.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment_desc.initialLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        attachment_desc.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

        VkAttachmentReference color_attachment = {};
        color_attachment.attachment = 0;
        color_attachment.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkSubpassDescription subpass = {};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color_attachment;

        VkSubpassDependency dependency = {};
        dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
        dependency.dstSubpass = 0;
        dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.srcAccessMask = 0;
        dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        VkRenderPassCreateInfo render_pass_info = {};
        render_pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        render_pass_info.attachmentCount = 1;
        render_pass_info.pAttachments = &attachment_desc;
        render_pass_info.subpassCount = 1;
        render_pass_info.pSubpasses = &subpass;
        render_pass_info.dependencyCount = 1;
        render_pass_info.pDependencies = &dependency;

        result = vkCreateRenderPass(device, &render_pass_info, NULL, &_vkRenderPass);
        if (result != VK_SUCCESS)
        {
            _vkRenderPass = VK_NULL_HANDLE;
            LOG_ERROR("vkCreateRenderPass error: {0:X}", (UINT) result);
            return;
        }
    }

    // Create The Image Views
    {
        VkImageViewCreateInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;

        info.format = pCreateInfo->imageFormat;
        info.components.r = VK_COMPONENT_SWIZZLE_R;
        info.components.g = VK_COMPONENT_SWIZZLE_G;
        info.components.b = VK_COMPONENT_SWIZZLE_B;
        info.components.a = VK_COMPONENT_SWIZZLE_A;

        VkImageSubresourceRange image_range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        info.subresourceRange = image_range;

        for (uint32_t i = 0; i < _scImageCount; i++)
        {
            ImGui_ImplVulkanH_Frame* fd = &_ImVulkan_Frames[i];
            fd->Backbuffer = images[i];
            info.image = fd->Backbuffer;

            result = vkCreateImageView(device, &info, NULL, &fd->BackbufferView);
            if (result != VK_SUCCESS)
            {
                fd->BackbufferView = VK_NULL_HANDLE;
                LOG_ERROR("vkCreateImageView error: {0:X}", (UINT) result);
                return;
            }

#ifdef VULKAN_DEBUG_LAYER
            SetVkObjectName(device, instance, VK_OBJECT_TYPE_IMAGE_VIEW, (UINT64) fd->BackbufferView,
                            "ImGui Backbuffer View");
#endif
        }
    }

    // Create frame Buffer
    {
        VkImageView attachment[1];
        VkFramebufferCreateInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        info.renderPass = _vkRenderPass;
        info.attachmentCount = 1;
        info.pAttachments = attachment;

        info.width = pCreateInfo->imageExtent.width;
        info.height = pCreateInfo->imageExtent.height;

        info.layers = 1;

        for (uint32_t i = 0; i < _scImageCount; i++)
        {
            ImGui_ImplVulkanH_Frame* fd = &_ImVulkan_Frames[i];
            attachment[0] = fd->BackbufferView;
            result = vkCreateFramebuffer(device, &info, NULL, &fd->Framebuffer);
            if (result != VK_SUCCESS)
            {
                fd->Framebuffer = VK_NULL_HANDLE;
                LOG_ERROR("vkCreateFramebuffer error: {0:X}", (UINT) result);
                return;
            }

#ifdef VULKAN_DEBUG_LAYER
            SetVkObjectName(device, instance, VK_OBJECT_TYPE_FRAMEBUFFER, (UINT64) fd->Framebuffer,
                            "ImGui Backbuffer Framebuffer");
#endif
        }
    }

    // Create command pools, command buffers, fences, and semaphores for every image
    for (uint32_t i = 0; i < _scImageCount; i++)
    {
        ImGui_ImplVulkanH_Frame* fd = &_ImVulkan_Frames[i];
        VkSemaphore* fsd = &_ImVulkan_Semaphores[i];
        {
            VkCommandPoolCreateInfo info = {};
            info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            info.queueFamilyIndex = queueFamily;
            result = vkCreateCommandPool(device, &info, NULL, &fd->CommandPool);
            if (result != VK_SUCCESS)
            {
                fd->CommandPool = VK_NULL_HANDLE;
                LOG_ERROR("vkCreateCommandPool error: {0:X}", (UINT) result);
                return;
            }

#ifdef VULKAN_DEBUG_LAYER
            SetVkObjectName(device, instance, VK_OBJECT_TYPE_COMMAND_POOL, (UINT64) fd->CommandPool,
                            "ImGui Backbuffer Command Pool");
#endif
        }

        {
            VkCommandBufferAllocateInfo info = {};
            info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            info.commandPool = fd->CommandPool;
            info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            info.commandBufferCount = 1;
            result = vkAllocateCommandBuffers(device, &info, &fd->CommandBuffer);
            if (result != VK_SUCCESS)
            {
                fd->CommandBuffer = VK_NULL_HANDLE;
                LOG_ERROR("vkAllocateCommandBuffers error: {0:X}", (UINT) result);
                return;
            }

#ifdef VULKAN_DEBUG_LAYER
            SetVkObjectName(device, instance, VK_OBJECT_TYPE_COMMAND_BUFFER, (UINT64) fd->CommandBuffer,
                            "ImGui Backbuffer Command Buffer");
#endif
        }

        {
            VkFenceCreateInfo info = {};
            info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            result = vkCreateFence(device, &info, NULL, &fd->Fence);
            if (result != VK_SUCCESS)
            {
                fd->Fence = VK_NULL_HANDLE;
                LOG_ERROR("vkCreateFence error: {0:X}", (UINT) result);
                return;
            }

#ifdef VULKAN_DEBUG_LAYER
            SetVkObjectName(device, instance, VK_OBJECT_TYPE_FENCE, (UINT64) fd->Fence, "ImGui Backbuffer Fence");
#endif
        }

        {
            VkSemaphoreCreateInfo info = {};
            info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            result = vkCreateSemaphore(device, &info, NULL, fsd);
            if (result != VK_SUCCESS)
            {
                *fsd = VK_NULL_HANDLE;
                LOG_ERROR("vkCreateSemaphore error: {0:X}", (UINT) result);
                return;
            }

#ifdef VULKAN_DEBUG_LAYER
            SetVkObjectName(device, instance, VK_OBJECT_TYPE_SEMAPHORE, (UINT64) fsd, "ImGui Backbuffer Semaphore");
#endif
        }
    }

    // Initialize ImGui and upload fonts
    {
        _ImVulkan_Info.Instance = instance;
        _ImVulkan_Info.PhysicalDevice = pd;
        _ImVulkan_Info.Device = device;
        _ImVulkan_Info.QueueFamily = queueFamily;
        _ImVulkan_Info.Queue = queue;
        _ImVulkan_Info.Subpass = 0;
        _ImVulkan_Info.MinImageCount = std::max(2u, pCreateInfo->minImageCount);
        _ImVulkan_Info.ImageCount = _scImageCount;
        _ImVulkan_Info.Allocator = NULL;
        _ImVulkan_Info.RenderPass = _vkRenderPass;

        // Another renderer backend still owns ImGui (the bridge's D3D12 menu was not let go): starting the Vulkan one
        // over it would leave both pointing at one context. No menu on this swapchain rather than a crash.
        if (ImGui::GetIO().BackendRendererUserData != nullptr && !VulkanBackendIsUp())
        {
            LOG_WARN("Vulkan menu: ImGui's renderer backend is still {}; the menu is not drawn on this swapchain",
                     ImGui::GetIO().BackendRendererName != nullptr ? ImGui::GetIO().BackendRendererName : "another one");
            return;
        }

        bool initResult = ImGui_ImplVulkan_Init(&_ImVulkan_Info);
        LOG_DEBUG("ImGui_ImplVulkan_Init result: {}", initResult);

        if (!initResult)
            return;

    }

    _vulkanObjectsCreated = true;
    State::Instance().menuOverlayIsVulkan = true;
    LOG_FUNC_RESULT(_vulkanObjectsCreated);
}

static bool ReleaseVulkanObjects()
{
    if (ownerAbandoned) return false;
    if (_ImVulkan_Info.Device == VK_NULL_HANDLE)
        return true;

    auto result = _ImVulkan_Info.Queue ? vkQueueWaitIdle(_ImVulkan_Info.Queue) : VK_SUCCESS;
    if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST)
    {
        LOG_WARN("Vulkan menu queue retirement unconfirmed: {0:X}", (UINT) result);
        return false;
    }
    if (VulkanBackendIsUp()) ImGui_ImplVulkan_Shutdown(false);

    for (size_t i = 0; i < _ImVulkan_Frames.size(); i++)
    {
        ImGui_ImplVulkanH_Frame* fd = &_ImVulkan_Frames[i];

        if (fd->Fence != VK_NULL_HANDLE)
        {
            vkDestroyFence(_ImVulkan_Info.Device, fd->Fence, VK_NULL_HANDLE);
            fd->Fence = VK_NULL_HANDLE;
        }

        if (fd->CommandBuffer != VK_NULL_HANDLE)
        {
            vkFreeCommandBuffers(_ImVulkan_Info.Device, fd->CommandPool, 1, &fd->CommandBuffer);
            fd->CommandBuffer = VK_NULL_HANDLE;
        }

        if (fd->CommandPool != VK_NULL_HANDLE)
        {
            vkDestroyCommandPool(_ImVulkan_Info.Device, fd->CommandPool, VK_NULL_HANDLE);
            fd->CommandPool = VK_NULL_HANDLE;
        }

        if (fd->Framebuffer != VK_NULL_HANDLE)
        {
            vkDestroyFramebuffer(_ImVulkan_Info.Device, fd->Framebuffer, VK_NULL_HANDLE);
            fd->Framebuffer = VK_NULL_HANDLE;
        }
        if (fd->BackbufferView != VK_NULL_HANDLE)
            vkDestroyImageView(_ImVulkan_Info.Device, fd->BackbufferView, VK_NULL_HANDLE);

        if (_ImVulkan_Semaphores[i] != VK_NULL_HANDLE)
        {
            vkDestroySemaphore(_ImVulkan_Info.Device, _ImVulkan_Semaphores[i], VK_NULL_HANDLE);
            _ImVulkan_Semaphores[i] = VK_NULL_HANDLE;
        }
    }

    if (_vkRenderPass) vkDestroyRenderPass(_ImVulkan_Info.Device, _vkRenderPass, nullptr);
    if (_ImVulkan_Info.DescriptorPool) vkDestroyDescriptorPool(_ImVulkan_Info.Device, _ImVulkan_Info.DescriptorPool, nullptr);
    _ImVulkan_Info = {};
    _vkRenderPass = VK_NULL_HANDLE;
    _menuSwapchain = VK_NULL_HANDLE;
    _ImVulkan_Frames.clear();
    _ImVulkan_Semaphores.clear();
    _scImageCount = 0;
    _vulkanObjectsCreated = false;
    State::Instance().menuOverlayIsVulkan = false;
    return true;
}

void MenuOverlayVk::ReleaseOwner(VkDevice device, VkSwapchainKHR chain)
{
    std::lock_guard lock(_vkPresentMutex);
    if (pendingMenu.device == device && (!chain || chain == pendingMenu.chain)) pendingMenu = {};
    if (device && _ImVulkan_Info.Device == device && (!chain || chain == _menuSwapchain) && !ReleaseVulkanObjects())
    {
        _vulkanObjectsCreated = false;
        State::Instance().menuOverlayIsVulkan = false;
        ownerAbandoned = true;
    }
}

bool MenuOverlayVk::QueuePresent(VkDevice device, VkQueue queue, uint32_t family, VkPresentInfoKHR* pPresentInfo, std::unique_lock<std::mutex>& lease)
{
    LOG_FUNC();

    std::unique_lock lock(_vkPresentMutex);
    if (ownerAbandoned || pPresentInfo->swapchainCount != 1 || !queue || family == UINT32_MAX) return true;
    const auto chain = pPresentInfo->pSwapchains[0];
    if (pendingMenu.chain == chain && pendingMenu.device == device)
    {
        uint32_t count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pendingMenu.physical, &count, nullptr);
        if (family >= count) return true;
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(pendingMenu.physical, &count, families.data());
        if (family >= count || !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) return true;
        auto pending = std::exchange(pendingMenu, PendingMenuChain{});
        CreateVulkanObjects(device, pending.physical, pending.instance, pending.window, &pending.description, &pending.chain, queue, family);
        if (_vulkanObjectsCreated) MenuOverlayBase::VulkanReady();
        else ReleaseVulkanObjects();
    }
    if (!_vulkanObjectsCreated || chain != _menuSwapchain || queue != _ImVulkan_Info.Queue)
        return true;

    if (!MenuOverlayBase::IsInited() || _ImVulkan_Info.Device == VK_NULL_HANDLE)
        return true;

    LOG_DEBUG("rendering menu, swapchain count: {0}", pPresentInfo->swapchainCount);

    ImGuiIO& io = ImGui::GetIO();
    (void) io;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    {
        const auto semaphoreIndex = pPresentInfo->pImageIndices[0];
        if (semaphoreIndex >= _scImageCount) return true;

        ImGui_ImplVulkan_NewFrame();

        if (State::Instance().delayMenuRenderBy > 0)
            State::Instance().delayMenuRenderBy--;

        if (MenuOverlayBase::RenderMenu())
        {
            ImGui::Render();
            if (State::Instance().delayMenuRenderBy == 0)
            {
                auto* data = ImGui::GetDrawData();
                if (!data) return true;
                if (data->Textures)
                {
                    bool retiring = false;
                    for (auto* texture : *data->Textures)
                        retiring |= texture->Status == ImTextureStatus_WantDestroy && texture->UnusedFrames >= static_cast<int>(_scImageCount);
                    if (retiring && vkQueueWaitIdle(_ImVulkan_Info.Queue) != VK_SUCCESS) return false;
                    if (!data->TotalIdxCount)
                    {
                        for (auto* texture : *data->Textures)
                            if (texture->Status != ImTextureStatus_OK) ImGui_ImplVulkan_UpdateTexture(texture);
                    }
                }
                if (!data->TotalIdxCount) return true;
                uint32_t idx = pPresentInfo->pImageIndices[0];
                ImGui_ImplVulkanH_Frame* fd = &_ImVulkan_Frames[idx];

                if (vkWaitForFences(_ImVulkan_Info.Device, 1, &fd->Fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) return false;

                {
                    if (vkResetCommandPool(_ImVulkan_Info.Device, fd->CommandPool, 0) != VK_SUCCESS) return false;
                    VkCommandBufferBeginInfo info = {};
                    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
                    info.flags |= VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                    if (vkBeginCommandBuffer(fd->CommandBuffer, &info) != VK_SUCCESS) return false;
                }

                {
                    VkRenderPassBeginInfo info = {};
                    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
                    info.renderPass = _vkRenderPass;
                    info.framebuffer = fd->Framebuffer;
                    info.renderArea.extent.width = static_cast<uint32_t>(ImGui::GetIO().DisplaySize.x);
                    info.renderArea.extent.height = static_cast<uint32_t>(ImGui::GetIO().DisplaySize.y);
                    vkCmdBeginRenderPass(fd->CommandBuffer, &info, VK_SUBPASS_CONTENTS_INLINE);
                }

                ImGui_ImplVulkan_RenderDrawData(data, fd->CommandBuffer);

                // Submit command buffer
                vkCmdEndRenderPass(fd->CommandBuffer);
                auto ecbResult = vkEndCommandBuffer(fd->CommandBuffer);
                if (ecbResult != VK_SUCCESS)
                {
                    LOG_ERROR("vkQueueSubmit error: {0:X}", (UINT) ecbResult);
                    return false;
                }

                // Submit queue and semaphores
                LOG_DEBUG("waitSemaphoreCount: {0}", pPresentInfo->waitSemaphoreCount);
                menuWaitStages.resize(pPresentInfo->waitSemaphoreCount, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

                VkSubmitInfo submit_info = {};
                submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                submit_info.commandBufferCount = 1;
                submit_info.pCommandBuffers = &fd->CommandBuffer;
                submit_info.pWaitDstStageMask = menuWaitStages.data();
                submit_info.waitSemaphoreCount = pPresentInfo->waitSemaphoreCount;
                submit_info.pWaitSemaphores = pPresentInfo->pWaitSemaphores;
                submit_info.signalSemaphoreCount = 1;
                submit_info.pSignalSemaphores = &_ImVulkan_Semaphores[semaphoreIndex];

                if (vkResetFences(_ImVulkan_Info.Device, 1, &fd->Fence) != VK_SUCCESS) return false;
                auto qResult = vkQueueSubmit(_ImVulkan_Info.Queue, 1, &submit_info, fd->Fence);
                if (qResult != VK_SUCCESS)
                {
                    _vulkanObjectsCreated = false;
                    LOG_ERROR("vkQueueSubmit error: {0:X}", (UINT) qResult);
                    return false;
                }

                pPresentInfo->waitSemaphoreCount = 1;
                pPresentInfo->pWaitSemaphores = &_ImVulkan_Semaphores[semaphoreIndex];
                lease = std::move(lock);
            }
        }
    }

    return true;
}

void MenuOverlayVk::HandOverToBridge()
{
    std::lock_guard lock(_vkPresentMutex);
    pendingMenu = {};
    ReleaseVulkanObjects();
}

void MenuOverlayVk::CreateSwapchain(VkDevice device, VkPhysicalDevice pd, VkInstance instance, HWND hwnd,
                                    const VkSwapchainCreateInfoKHR* pCreateInfo,
                                    const VkAllocationCallbacks* pAllocator, VkSwapchainKHR* pSwapchain)
{
    LOG_FUNC();

    std::lock_guard lock(_vkPresentMutex);
    if (!device || !pd || !instance || !hwnd || !pCreateInfo || !pSwapchain || !*pSwapchain || !ReleaseVulkanObjects()) return;
    pendingMenu = {device, pd, instance, hwnd, *pSwapchain};
    pendingMenu.description.minImageCount = pCreateInfo->minImageCount;
    pendingMenu.description.imageExtent = pCreateInfo->imageExtent;
    pendingMenu.description.imageFormat = pCreateInfo->imageFormat;
}
