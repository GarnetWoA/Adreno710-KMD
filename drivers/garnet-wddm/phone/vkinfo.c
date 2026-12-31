/* What a Vulkan program sees through the system loader. PASS: one Turnip, whose LUID is the one DXGI gives, loaded from the driver store. */
#define COBJMACROS
#include <windows.h>
#include <dxgi.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>
int main(void)
{
   HMODULE m = LoadLibraryA("vulkan-1.dll");
   if (!m) { puts("FAIL no vulkan-1.dll"); return 1; }
   PFN_vkGetInstanceProcAddr gpa = (void *) GetProcAddress(m, "vkGetInstanceProcAddr");
   VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
   VkInstanceCreateInfo ci = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
   VkInstance vk;
   VkResult r = ((PFN_vkCreateInstance) gpa(NULL, "vkCreateInstance"))(&ci, NULL, &vk);
   if (r) { printf("FAIL vkCreateInstance %d\n", r); return 1; }
   VkPhysicalDevice d[8]; uint32_t n = 8; int turnip = 0, same = 0;
   r = ((PFN_vkEnumeratePhysicalDevices) gpa(vk, "vkEnumeratePhysicalDevices"))(vk, &n, d);
   printf("devices %u result %d\n", n, r);
   for (uint32_t i = 0; !r && i < n; i++) {
      VkPhysicalDeviceIDProperties id = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
      VkPhysicalDeviceProperties2 p = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id };
      ((PFN_vkGetPhysicalDeviceProperties2) gpa(vk, "vkGetPhysicalDeviceProperties2"))(d[i], &p);
      LUID l; memcpy(&l, id.deviceLUID, 8);
      printf("%s api %u.%u luid %08lx:%08lx valid %u\n", p.properties.deviceName, VK_API_VERSION_MAJOR(p.properties.apiVersion), VK_API_VERSION_MINOR(p.properties.apiVersion), l.HighPart, l.LowPart, id.deviceLUIDValid);
      if (!strstr(p.properties.deviceName, "Turnip")) continue;
      turnip++;
      IDXGIFactory1 *f; IDXGIAdapter1 *a;
      if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **) &f))) continue;
      for (UINT k = 0; IDXGIFactory1_EnumAdapters1(f, k, &a) == S_OK; k++) {
         DXGI_ADAPTER_DESC1 q; IDXGIAdapter1_GetDesc1(a, &q);
         printf("dxgi %ls luid %08lx:%08lx\n", q.Description, q.AdapterLuid.HighPart, q.AdapterLuid.LowPart);
         same |= id.deviceLUIDValid && !memcmp(&q.AdapterLuid, &l, 8);
      }
   }
   HMODULE u = GetModuleHandleA("libvulkan_freedreno.dll"); char path[MAX_PATH] = "";
   if (u) GetModuleFileNameA(u, path, sizeof(path));
   printf("driver %s\n", path);
   int ok = turnip == 1 && same && strstr(_strlwr(path), "driverstore");
   puts(ok ? "PASS" : "FAIL");
   return !ok;
}
