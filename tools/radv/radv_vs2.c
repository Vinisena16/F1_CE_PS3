// radv_stats <vlist.txt> <spv folder> : RADV's own statistics of the generic and the specialised fragment shaders, compiled for the
// GPU of RADV_FORCE_FAMILY (null winsys: no such GPU needed)
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>
#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "%s: %d\n", #x, r_); exit(1); } } while (0)
static VkDevice dev;
static VkPipelineLayout pl;
static double build_ms[2];   // time in vkCreateGraphicsPipelines: generic, specialised
static int built[2];
static PFN_vkGetPipelineExecutablePropertiesKHR gp;
static PFN_vkGetPipelineExecutableStatisticsKHR gs;
static VkShaderModule load(const char* dir, const char* key) {
    char p[512];
    snprintf(p, sizeof(p), "%s/%s.spv", dir, key);
    FILE* f = fopen(p, "rb");
    if (!f) { fprintf(stderr, "no %s\n", p); return 0; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t* d = malloc(n);
    if (fread(d, 1, n, f) != (size_t)n) exit(1);
    fclose(f);
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, n, d};
    VkShaderModule m; CK(vkCreateShaderModule(dev, &ci, 0, &m)); free(d);
    return m;
}
static void stats(const char* tag, const char* fh, VkShaderModule vs, VkShaderModule fs, int cls, const int32_t* w) {
    static const VkDynamicState dyn[] = {
        VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
        VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT, VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT, VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT,
        VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT, VK_DYNAMIC_STATE_RASTERIZATION_SAMPLES_EXT};
    static const VkPrimitiveTopology topo[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
    VkSpecializationMapEntry e[35];
    for (uint32_t i = 0; i < 35; i++) { e[i].constantID = i < 18 ? i : i + 2; e[i].offset = i * 4; e[i].size = 4; }
    VkSpecializationInfo si = {35, e, 140, w};
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs; st[0].pName = "main"; st[0].pSpecializationInfo = w ? &si : 0;
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main"; st[1].pSpecializationInfo = w ? &si : 0;
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = topo[cls];
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState att; memset(&att, 0, sizeof(att));
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1; cb.pAttachments = &att;
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = sizeof(dyn) / sizeof(dyn[0]); dy.pDynamicStates = dyn;
    VkFormat cf = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo rc = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rc.colorAttachmentCount = 1; rc.pColorAttachmentFormats = &cf;
    rc.depthAttachmentFormat = rc.stencilAttachmentFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
    VkGraphicsPipelineCreateInfo pi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pi.pNext = &rc; pi.flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
    pi.stageCount = 2; pi.pStages = st; pi.pVertexInputState = &vi; pi.pInputAssemblyState = &ia; pi.pViewportState = &vp;
    pi.pRasterizationState = &rs; pi.pMultisampleState = &ms; pi.pDepthStencilState = &ds; pi.pColorBlendState = &cb; pi.pDynamicState = &dy;
    pi.layout = pl;
    VkPipeline p;
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    CK(vkCreateGraphicsPipelines(dev, 0, 1, &pi, 0, &p));
    clock_gettime(CLOCK_MONOTONIC, &t1);
    { const int k = tag[0] == 's'; build_ms[k] += (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6; built[k]++; }
    VkPipelineInfoKHR in = {VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, 0, p};
    uint32_t n = 8;
    VkPipelineExecutablePropertiesKHR pr[8];
    for (int i = 0; i < 8; i++) { memset(&pr[i], 0, sizeof(pr[i])); pr[i].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR; }
    CK(gp(dev, &in, &n, pr));
    for (uint32_t i = 0; i < n; i++) {
        if (!(pr[i].stages & VK_SHADER_STAGE_VERTEX_BIT)) continue;
        VkPipelineExecutableInfoKHR ei = {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, 0, p, i};
        uint32_t m = 64;
        VkPipelineExecutableStatisticKHR s[64];
        for (int k = 0; k < 64; k++) { memset(&s[k], 0, sizeof(s[k])); s[k].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR; }
        CK(gs(dev, &ei, &m, s));
        printf("%s\t%s\tsubgroup=%u", fh, tag, pr[i].subgroupSize);
        for (uint32_t k = 0; k < m; k++) {
            double v = s[k].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR ? s[k].value.f64
                     : s[k].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR ? (double)s[k].value.u64
                     : s[k].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR ? (double)s[k].value.i64 : (double)s[k].value.b32;
            printf("\t%s=%g", s[k].name, v);
        }
        printf("\n");
    }
    vkDestroyPipeline(dev, p, 0);
}
int main(int argc, char** argv) {
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ic = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ic.pApplicationInfo = &app;
    VkInstance inst; CK(vkCreateInstance(&ic, 0, &inst));
    uint32_t n = 8; VkPhysicalDevice pd[8]; vkEnumeratePhysicalDevices(inst, &n, pd);
    if (!n) { fprintf(stderr, "no device\n"); return 1; }
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd[0], &pp);
    fprintf(stderr, "device: %s\n", pp.deviceName);
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pe = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR}; pe.pipelineExecutableInfo = 1;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT e3 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT}; e3.pNext = &pe;
    e3.extendedDynamicState3ColorBlendEnable = e3.extendedDynamicState3ColorBlendEquation = e3.extendedDynamicState3ColorWriteMask = 1;
    e3.extendedDynamicState3AlphaToCoverageEnable = e3.extendedDynamicState3RasterizationSamples = 1;
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES}; f13.pNext = &e3; f13.dynamicRendering = f13.synchronization2 = 1;
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES}; f12.pNext = &f13;
    f12.timelineSemaphore = f12.scalarBlockLayout = f12.runtimeDescriptorArray = f12.descriptorBindingPartiallyBound = 1;
    f12.descriptorBindingSampledImageUpdateAfterBind = f12.descriptorBindingUpdateUnusedWhilePending = 1;
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2}; f2.pNext = &f12;
    f2.features.textureCompressionBC = f2.features.shaderSampledImageArrayDynamicIndexing = 1;
    const char* ex[] = {VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME};
    float prio = 1;
    VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueCount = 1; qi.pQueuePriorities = &prio;
    VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; di.pNext = &f2; di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = 2; di.ppEnabledExtensionNames = ex;
    CK(vkCreateDevice(pd[0], &di, 0, &dev));
    gp = (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(dev, "vkGetPipelineExecutablePropertiesKHR");
    gs = (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(dev, "vkGetPipelineExecutableStatisticsKHR");
    VkDescriptorSetLayoutBinding b0[5]; memset(b0, 0, sizeof(b0));
    for (uint32_t i = 0; i < 5; i++) { b0[i].binding = i; b0[i].descriptorType = i < 3 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; b0[i].descriptorCount = 1; b0[i].stageFlags = 17; }
    VkDescriptorSetLayoutCreateInfo lc = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; lc.bindingCount = 5; lc.pBindings = b0;
    VkDescriptorSetLayout l[2]; CK(vkCreateDescriptorSetLayout(dev, &lc, 0, &l[0]));
    VkDescriptorSetLayoutBinding b1[2]; memset(b1, 0, sizeof(b1));
    for (uint32_t i = 0; i < 2; i++) { b1[i].binding = i; b1[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; b1[i].descriptorCount = 8192; b1[i].stageFlags = 17; }
    VkDescriptorBindingFlags bf[2] = {7, 7};
    bf[0] = bf[1] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo fi = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, 0, 2, bf};
    lc.pNext = &fi; lc.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT; lc.bindingCount = 2; lc.pBindings = b1;
    CK(vkCreateDescriptorSetLayout(dev, &lc, 0, &l[1]));
    VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 40};
    VkPipelineLayoutCreateInfo pc = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pc.setLayoutCount = 2; pc.pSetLayouts = l; pc.pushConstantRangeCount = 1; pc.pPushConstantRanges = &pr;
    CK(vkCreatePipelineLayout(dev, &pc, 0, &pl));
    FILE* f = fopen(argv[1], "r");
    int part = argc > 3 ? atoi(argv[3]) : 0, parts = argc > 4 ? atoi(argv[4]) : 1, i = 0;
    char fh[32], vk[32], fk[32];
    int cls;
    while (fscanf(f, "%31s %31s %31s %d", fh, vk, fk, &cls) == 4) {
        int32_t w[35];
        for (int k = 0; k < 35; k++) if (fscanf(f, "%d", &w[k]) != 1) return 1;
        if (i++ % parts != part) continue;
        VkShaderModule vs = load(argv[2], vk), fs = load(argv[2], fk);
        if (!vs || !fs) continue;
        char tag[32];
        snprintf(tag, sizeof(tag), "g%d", i); stats(tag, fh, vs, fs, cls, 0);
        snprintf(tag, sizeof(tag), "s%d", i); stats(tag, fh, vs, fs, cls, w);
        vkDestroyShaderModule(dev, vs, 0); vkDestroyShaderModule(dev, fs, 0);
    }
    fprintf(stderr, "pipelines built: %d generic, %.1f ms each; %d specialised, %.1f ms each\n", built[0], build_ms[0] / (built[0] ? built[0] : 1), built[1], build_ms[1] / (built[1] ? built[1] : 1));
    return 0;
}
