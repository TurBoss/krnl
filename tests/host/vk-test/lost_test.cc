// libvk after GPU resets: what returns VK_ERROR_DEVICE_LOST, and that a new device works
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <vulkan/vulkan.h>
#include <cstdio>

extern "C" void vk_host_reset(bool counted, bool queries, bool down);
extern "C" void vk_host_busy(bool on);
extern "C" uint32_t vk_host_polls();
extern "C" void vk_host_refuse(int32_t status);

static int checks, failed;
static void want(VkResult got, VkResult expected, const char* what) {
    ++checks;
    if (got != expected) ++failed, std::printf("FAIL %s: %d, expected %d\n", what, got, expected);
}

struct Dev {
    VkDevice d = VK_NULL_HANDLE;
    VkQueue q{};
    VkBuffer b{};
    VkDeviceMemory m{};
    VkCommandPool p{};
    VkCommandBuffer c{};
    VkFence f{};
    VkQueryPool qp{};
    VkResult made;

    explicit Dev(VkPhysicalDevice phys) {
        const float prio = 1;
        VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &prio};
        VkDeviceCreateInfo di{};
        di.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, di.queueCreateInfoCount = 1, di.pQueueCreateInfos = &qi;
        if ((made = vkCreateDevice(phys, &di, nullptr, &d)) != VK_SUCCESS) return;
        vkGetDeviceQueue(d, 0, 0, &q);
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, bi.size = 4096, bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        want(vkCreateBuffer(d, &bi, nullptr, &b), VK_SUCCESS, "buffer");
        VkMemoryRequirements mr;
        vkGetBufferMemoryRequirements(d, b, &mr);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, 0};
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(phys, &mp);
        while (!(mr.memoryTypeBits >> ai.memoryTypeIndex & 1) ||
               !(mp.memoryTypes[ai.memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
            ++ai.memoryTypeIndex;
        want(vkAllocateMemory(d, &ai, nullptr, &m), VK_SUCCESS, "memory");
        vkBindBufferMemory(d, b, m, 0);
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0};
        vkCreateCommandPool(d, &pi, nullptr, &p);
        VkCommandBufferAllocateInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, p, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        vkAllocateCommandBuffers(d, &ci, &c);
        VkQueryPoolCreateInfo qpi{};
        qpi.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, qpi.queryType = VK_QUERY_TYPE_OCCLUSION, qpi.queryCount = 1;
        vkCreateQueryPool(d, &qpi, nullptr, &qp);
        VkCommandBufferBeginInfo bb{};
        bb.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        vkBeginCommandBuffer(c, &bb), vkCmdFillBuffer(c, b, 0, 4096, 0x12345678), vkEndCommandBuffer(c);
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
        vkCreateFence(d, &fi, nullptr, &f);
    }
    ~Dev() {
        if (!d) return;
        vkDestroyQueryPool(d, qp, nullptr), vkDestroyFence(d, f, nullptr), vkDestroyCommandPool(d, p, nullptr);
        vkDestroyBuffer(d, b, nullptr), vkFreeMemory(d, m, nullptr), vkDestroyDevice(d, nullptr);
    }
    VkResult submit(VkFence with) {
        VkSubmitInfo s{};
        s.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, s.commandBufferCount = 1, s.pCommandBuffers = &c;
        return vkQueueSubmit(q, 1, &s, with);
    }
    void all(VkResult r, const char* what) {
        std::printf("%s\n", what);
        uint64_t v;
        want(submit(VK_NULL_HANDLE), r, "vkQueueSubmit");
        want(vkWaitForFences(d, 1, &f, VK_TRUE, 1000000), r, "vkWaitForFences");
        want(vkGetFenceStatus(d, f), r, "vkGetFenceStatus");
        want(vkQueueWaitIdle(q), r, "vkQueueWaitIdle"), want(vkDeviceWaitIdle(d), r, "vkDeviceWaitIdle");
        const VkResult g = vkGetQueryPoolResults(d, qp, 0, 1, 8, &v, 8, VK_QUERY_RESULT_64_BIT);
        want(g, r == VK_SUCCESS ? VK_NOT_READY : r, "vkGetQueryPoolResults");
    }
};

static void is(bool ok, const char* what) {
    ++checks;
    if (!ok) ++failed, std::printf("FAIL %s\n", what);
}

// Fences, events and queries follow the GPU, and what the host writes meanwhile stays
static void async(VkPhysicalDevice phys) {
    std::printf("fences follow the GPU\n");
    Dev a(phys);
    void* map = nullptr;
    want(vkMapMemory(a.d, a.m, 0, VK_WHOLE_SIZE, 0, &map), VK_SUCCESS, "map");
    if (!map) return;
    auto* w = static_cast<uint32_t*>(map);
    const VkEventCreateInfo eci{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO, nullptr, 0};
    VkEvent e;
    vkCreateEvent(a.d, &eci, nullptr, &e);
    VkCommandBufferBeginInfo bb{};
    bb.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    auto record = [&](bool set) {
        vkBeginCommandBuffer(a.c, &bb);
        vkCmdResetQueryPool(a.c, a.qp, 0, 1);
        vkCmdBeginQuery(a.c, a.qp, 0, 0), vkCmdEndQuery(a.c, a.qp, 0);
        vkCmdFillBuffer(a.c, a.b, 0, 16, 7), vkCmdFillBuffer(a.c, a.b, 4080, 16, 8);
        if (set) vkCmdSetEvent(a.c, e, VK_PIPELINE_STAGE_TRANSFER_BIT);
        else vkCmdResetEvent(a.c, e, VK_PIPELINE_STAGE_TRANSFER_BIT);
        vkEndCommandBuffer(a.c);
    };
    uint64_t v = 99;
    auto query = [&](VkQueryResultFlags f) { return vkGetQueryPoolResults(a.d, a.qp, 0, 1, 8, &v, 8, VK_QUERY_RESULT_64_BIT | f); };
    record(true);
    vk_host_busy(true);
    want(a.submit(a.f), VK_SUCCESS, "submit");
    want(vkGetFenceStatus(a.d, a.f), VK_NOT_READY, "fence while the GPU works");
    want(vkWaitForFences(a.d, 1, &a.f, VK_TRUE, 0), VK_TIMEOUT, "wait without time");
    want(vkWaitForFences(a.d, 1, &a.f, VK_TRUE, 1000000), VK_TIMEOUT, "wait for a millisecond");
    want(vkGetEventStatus(a.d, e), VK_EVENT_RESET, "event while the GPU works"), want(query(0), VK_NOT_READY, "query while the GPU works");
    is(w[0] == 0 && w[1020] == 0, "nothing read back yet");
    w[100] = 0x11, reinterpret_cast<uint8_t*>(w)[2001] = 0x22; // within the range that is read back
    vk_host_busy(false);
    want(vkWaitForFences(a.d, 1, &a.f, VK_TRUE, ~uint64_t{0}), VK_SUCCESS, "wait"), want(vkGetEventStatus(a.d, e), VK_EVENT_SET, "event");
    want(query(0), VK_SUCCESS, "query"), is(v == 0, "its value");
    is(w[0] == 7 && w[3] == 7 && w[4] == 0 && w[1019] == 0 && w[1020] == 8 && w[1023] == 8, "GPU writes");
    is(w[100] == 0x11 && w[500] == 0x2200, "host writes meanwhile");
    const uint32_t polls = vk_host_polls();
    want(vkGetFenceStatus(a.d, a.f), VK_SUCCESS, "signaled"), want(vkQueueWaitIdle(a.q), VK_SUCCESS, "idle");
    is(vk_host_polls() == polls, "no polls once all is complete");

    record(false);
    vkResetFences(a.d, 1, &a.f);
    vk_host_busy(true);
    want(a.submit(VK_NULL_HANDLE), VK_SUCCESS, "submit"), want(vkGetEventStatus(a.d, e), VK_EVENT_SET, "event until its reset completes");
    want(vkQueueSubmit(a.q, 0, nullptr, a.f), VK_SUCCESS, "fence alone");
    want(vkGetFenceStatus(a.d, a.f), VK_NOT_READY, "it waits for the earlier submission");
    vk_host_busy(false);
    want(vkWaitForFences(a.d, 1, &a.f, VK_TRUE, ~uint64_t{0}), VK_SUCCESS, "wait"), want(vkGetEventStatus(a.d, e), VK_EVENT_RESET, "event reset");

    vkResetFences(a.d, 1, &a.f);
    vk_host_refuse(-22);
    want(a.submit(a.f), VK_ERROR_UNKNOWN, "refused commands");
    want(vkWaitForFences(a.d, 1, &a.f, VK_TRUE, ~uint64_t{0}), VK_SUCCESS, "their fence does not hang");

    for (uint32_t i = 0; i < 2000; ++i)
        if (a.submit(VK_NULL_HANDLE) != VK_SUCCESS) is(false, "submissions without a wait");
    want(vkDeviceWaitIdle(a.d), VK_SUCCESS, "idle after them");
    Dev b(phys); // of the same process: its pipe queries are others
    vkResetFences(a.d, 1, &a.f);
    want(b.submit(b.f), VK_SUCCESS, "second device"), want(a.submit(a.f), VK_SUCCESS, "first device");
    want(vkWaitForFences(b.d, 1, &b.f, VK_TRUE, ~uint64_t{0}), VK_SUCCESS, "its fence");
    want(vkWaitForFences(a.d, 1, &a.f, VK_TRUE, ~uint64_t{0}), VK_SUCCESS, "and the other");
    vkDestroyEvent(a.d, e, nullptr);
}

int main() {
    VkInstanceCreateInfo ii{};
    ii.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    VkInstance inst;
    want(vkCreateInstance(&ii, nullptr, &inst), VK_SUCCESS, "instance");
    uint32_t n = 1;
    VkPhysicalDevice phys;
    vkEnumeratePhysicalDevices(inst, &n, &phys);
    async(phys);
    {
        Dev a(phys);
        want(a.made, VK_SUCCESS, "device"), want(a.submit(a.f), VK_SUCCESS, "submit"), a.all(VK_SUCCESS, "before a reset");
        vk_host_reset(true, false, false);
        a.all(VK_ERROR_DEVICE_LOST, "work lost, found by the next submission");
        Dev b(phys);
        want(b.made, VK_SUCCESS, "second device"), want(b.submit(b.f), VK_SUCCESS, "submit"), b.all(VK_SUCCESS, "a new device starts clean");
        want(a.submit(VK_NULL_HANDLE), VK_ERROR_DEVICE_LOST, "the first one stays lost");
        want(b.submit(VK_NULL_HANDLE), VK_SUCCESS, "submit before the reset");
        vk_host_reset(true, true, false);
        want(vkQueueWaitIdle(b.q), VK_ERROR_DEVICE_LOST, "found by the wait for the last submission");
        vk_host_reset(false, false, false);
        b.all(VK_ERROR_DEVICE_LOST, "and it stays lost");
    }
    {
        Dev d(phys); // a refused command is an error of that call only
        want(d.submit(VK_NULL_HANDLE), VK_SUCCESS, "submit"), vk_host_refuse(-22);
        want(d.submit(VK_NULL_HANDLE), VK_ERROR_UNKNOWN, "refused submission");
        want(d.submit(d.f), VK_SUCCESS, "submit after a refused one"), d.all(VK_SUCCESS, "the device lives on");
        vk_host_refuse(1);
        want(d.submit(VK_NULL_HANDLE), VK_ERROR_DEVICE_LOST, "no answer"), d.all(VK_ERROR_DEVICE_LOST, "the server is gone");
    }
    vk_host_reset(true, false, true);
    {
        Dev c(phys);
        want(c.made, VK_ERROR_DEVICE_LOST, "no device on a GPU that is down");
    }
    vkDestroyInstance(inst, nullptr);
    std::printf("lost_test: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
