#define _CRT_SECURE_NO_WARNINGS
#ifdef _WIN32
#pragma comment(linker, "/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup")
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <setupapi.h>
#include <batclass.h>
#include <devguid.h>
#include <winioctl.h>
#include <shellapi.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <dwmapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <mmsystem.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pawnio_modules.h"

/* =========================================================================
 * Helpers
 * ========================================================================= */

static double now_sec(void) {
    static LARGE_INTEGER freq = {0};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER cnt;
    QueryPerformanceCounter(&cnt);
    return (double)cnt.QuadPart / (double)freq.QuadPart;
}

static size_t append_str(uint8_t *buf, size_t cap, size_t pos, const char *s) {
    if (!s || pos >= cap) return pos;
    size_t n = strlen(s);
    if (pos + n > cap) n = cap - pos;
    if (n > 0) memcpy(buf + pos, s, n);
    return pos + n;
}

static void sanitize_field(char *s) {
    if (!s) return;
    for (; *s; ++s) {
        if (*s == '\t' || *s == '\r' || *s == '\n') *s = ' ';
    }
}

static void trim_spaces(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
    size_t start = 0;
    while (s[start] == ' ' || s[start] == '\t') start++;
    if (start > 0) memmove(s, s + start, len - start + 1);
}

static int reg_read_string(HKEY root, const char *subkey, const char *value, char *out, size_t out_sz) {
    HKEY hk = NULL;
    if (RegOpenKeyExA(root, subkey, 0, KEY_READ, &hk) != ERROR_SUCCESS) return 0;
    DWORD type = 0;
    DWORD sz = (DWORD)out_sz;
    LONG rc = RegQueryValueExA(hk, value, NULL, &type, (LPBYTE)out, &sz);
    RegCloseKey(hk);
    if (rc != ERROR_SUCCESS) return 0;
    if (type == REG_MULTI_SZ || type == REG_SZ || type == REG_EXPAND_SZ) {
        out[out_sz - 1] = '\0';
        sanitize_field(out);
        trim_spaces(out);
        return 1;
    }
    return 0;
}

static int reg_read_dword(HKEY root, const char *subkey, const char *value, DWORD *out) {
    HKEY hk = NULL;
    if (RegOpenKeyExA(root, subkey, 0, KEY_READ, &hk) != ERROR_SUCCESS) return 0;
    DWORD type = 0;
    DWORD sz = sizeof(DWORD);
    LONG rc = RegQueryValueExA(hk, value, NULL, &type, (LPBYTE)out, &sz);
    RegCloseKey(hk);
    return (rc == ERROR_SUCCESS && type == REG_DWORD) ? 1 : 0;
}

/* =========================================================================
 * System Specs
 * ========================================================================= */

static uint32_t count_physical_cores(void) {
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len);
    if (len == 0) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        return si.dwNumberOfProcessors > 0 ? si.dwNumberOfProcessors : 1;
    }
    uint8_t *buf = (uint8_t *)malloc(len);
    if (!buf) return 1;
    uint32_t cores = 0;
    if (GetLogicalProcessorInformationEx(RelationProcessorCore, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf, &len)) {
        DWORD off = 0;
        while (off < len) {
            PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX info = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf + off);
            if (info->Relationship == RelationProcessorCore) cores++;
            if (info->Size == 0) break;
            off += info->Size;
        }
    }
    free(buf);
    return cores > 0 ? cores : 1;
}

static void get_primary_gpu(char *name_out, size_t name_sz, uint64_t *vram_mb_out) {
    snprintf(name_out, name_sz, "Unknown GPU");
    *vram_mb_out = 0;
    IDXGIFactory1 *factory = NULL;
    if (SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory)) && factory) {
        IDXGIAdapter1 *adapter = NULL;
        if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(factory, 0, &adapter)) && adapter) {
            DXGI_ADAPTER_DESC1 desc;
            if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &desc))) {
                WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name_out, (int)name_sz, NULL, NULL);
                sanitize_field(name_out);
                trim_spaces(name_out);
                *vram_mb_out = (uint64_t)(desc.DedicatedVideoMemory / (1024ULL * 1024ULL));
            }
            IDXGIAdapter1_Release(adapter);
        }
        IDXGIFactory1_Release(factory);
    }
}

uint64_t hw_stress_get_specs(uint8_t *buf, size_t cap) {
    char comp[128] = "Windows-PC";
    DWORD comp_sz = sizeof(comp);
    GetComputerNameA(comp, &comp_sz);
    sanitize_field(comp);

    char mfg[128] = "Unknown";
    char model[128] = "Unknown";
    char bios[128] = "Unknown";
    reg_read_string(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\BIOS", "SystemManufacturer", mfg, sizeof(mfg));
    reg_read_string(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\BIOS", "SystemProductName", model, sizeof(model));
    reg_read_string(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\BIOS", "BIOSVersion", bios, sizeof(bios));

    char os_name[128] = "Windows";
    char os_disp[64] = "";
    char os_build[64] = "";
    reg_read_string(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "ProductName", os_name, sizeof(os_name));
    reg_read_string(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "DisplayVersion", os_disp, sizeof(os_disp));
    reg_read_string(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuildNumber", os_build, sizeof(os_build));
    char os_full[256];
    if (os_disp[0]) {
        snprintf(os_full, sizeof(os_full), "%s %s (Build %s)", os_name, os_disp, os_build);
    } else {
        snprintf(os_full, sizeof(os_full), "%s (Build %s)", os_name, os_build);
    }

    char cpu_name[256] = "Unknown CPU";
    DWORD cpu_mhz = 0;
    reg_read_string(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString", cpu_name, sizeof(cpu_name));
    reg_read_dword(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "~MHz", &cpu_mhz);

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uint32_t threads = si.dwNumberOfProcessors > 0 ? si.dwNumberOfProcessors : 1;
    uint32_t cores = count_physical_cores();

    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    double ram_gb = 0.0;
    uint64_t avail_mb = 0;
    if (GlobalMemoryStatusEx(&ms)) {
        ram_gb = (double)ms.ullTotalPhys / (1024.0 * 1024.0 * 1024.0);
        avail_mb = (uint64_t)(ms.ullAvailPhys / (1024ULL * 1024ULL));
    }

    char gpu_name[256];
    uint64_t gpu_vram_mb = 0;
    get_primary_gpu(gpu_name, sizeof(gpu_name), &gpu_vram_mb);

    ULARGE_INTEGER free_bytes = {0}, total_bytes = {0}, total_free = {0};
    double disk_gb = 0.0;
    double disk_free_gb = 0.0;
    if (GetDiskFreeSpaceExA("C:\\", &free_bytes, &total_bytes, &total_free)) {
        disk_gb = (double)total_bytes.QuadPart / (1024.0 * 1024.0 * 1024.0);
        disk_free_gb = (double)free_bytes.QuadPart / (1024.0 * 1024.0 * 1024.0);
    }
    char disk_str[256];
    snprintf(disk_str, sizeof(disk_str), "System Volume C: (%.0f GB total, %.0f GB free)", disk_gb, disk_free_gb);

    char tmp[1024];
    size_t pos = 0;
    snprintf(tmp, sizeof(tmp),
        "computer=%s\n"
        "manufacturer=%s\n"
        "model=%s\n"
        "bios=%s\n"
        "os=%s\n"
        "cpu=%s\n"
        "cores=%u\n"
        "threads=%u\n"
        "base_mhz=%u\n"
        "ram_gb=%.1f\n"
        "avail_ram_mb=%llu\n"
        "gpu=%s\n"
        "gpu_vram_mb=%llu\n"
        "disk=%s\n",
        comp, mfg, model, bios, os_full, cpu_name,
        cores, threads, (unsigned)cpu_mhz,
        ram_gb, (unsigned long long)avail_mb,
        gpu_name, (unsigned long long)gpu_vram_mb,
        disk_str);
    pos = append_str(buf, cap, pos, tmp);
    return (uint64_t)pos;
}

/* =========================================================================
 * Battery Health (Win32 Power + SetupAPI Battery IOCTL)
 * ========================================================================= */

uint64_t hw_stress_get_battery(uint8_t *buf, size_t cap) {
    int present = 0;
    char name[128] = "None";
    char mfg[128] = "N/A";
    char serial[128] = "N/A";
    char chem[32] = "N/A";
    uint32_t design_mwh = 0;
    uint32_t full_mwh = 0;
    uint32_t cycle_count = 0;
    uint32_t voltage_mv = 0;
    int charge_pct = 0;
    char power_src[64] = "Unknown";

    SYSTEM_POWER_STATUS sps;
    if (GetSystemPowerStatus(&sps)) {
        if (sps.BatteryFlag != 128 && sps.BatteryFlag != 255) {
            present = 1;
            if (sps.BatteryLifePercent <= 100) charge_pct = (int)sps.BatteryLifePercent;
        }
        if (sps.ACLineStatus == 0) {
            snprintf(power_src, sizeof(power_src), "On Battery (Discharging)");
        } else if (sps.ACLineStatus == 1) {
            if (sps.BatteryFlag & 8) snprintf(power_src, sizeof(power_src), "AC Power (Charging)");
            else snprintf(power_src, sizeof(power_src), "AC Power (Plugged In)");
        }
    }

    HDEVINFO hdev = SetupDiGetClassDevsW(&GUID_DEVCLASS_BATTERY, 0, 0, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hdev != INVALID_HANDLE_VALUE) {
        SP_DEVICE_INTERFACE_DATA did;
        did.cbSize = sizeof(did);
        if (SetupDiEnumDeviceInterfaces(hdev, 0, &GUID_DEVCLASS_BATTERY, 0, &did)) {
            DWORD req_sz = 0;
            SetupDiGetDeviceInterfaceDetailW(hdev, &did, NULL, 0, &req_sz, NULL);
            if (req_sz > 0) {
                PSP_DEVICE_INTERFACE_DETAIL_DATA_W pdid = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)malloc(req_sz);
                if (pdid) {
                    pdid->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
                    if (SetupDiGetDeviceInterfaceDetailW(hdev, &did, pdid, req_sz, NULL, NULL)) {
                        HANDLE hb = CreateFileW(pdid->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                                FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                                                FILE_ATTRIBUTE_NORMAL, NULL);
                        if (hb != INVALID_HANDLE_VALUE) {
                            ULONG tag = 0;
                            ULONG wait = 0;
                            DWORD bytes = 0;
                            if (DeviceIoControl(hb, IOCTL_BATTERY_QUERY_TAG, &wait, sizeof(wait), &tag, sizeof(tag), &bytes, NULL) && tag != 0) {
                                present = 1;
                                BATTERY_QUERY_INFORMATION bqi;
                                ZeroMemory(&bqi, sizeof(bqi));
                                bqi.BatteryTag = tag;
                                bqi.InformationLevel = BatteryInformation;
                                BATTERY_INFORMATION bi;
                                ZeroMemory(&bi, sizeof(bi));
                                if (DeviceIoControl(hb, IOCTL_BATTERY_QUERY_INFORMATION, &bqi, sizeof(bqi), &bi, sizeof(bi), &bytes, NULL)) {
                                    design_mwh = (uint32_t)bi.DesignedCapacity;
                                    full_mwh = (uint32_t)bi.FullChargedCapacity;
                                    cycle_count = (uint32_t)bi.CycleCount;
                                    char cbuf[5];
                                    memcpy(cbuf, bi.Chemistry, 4);
                                    cbuf[4] = '\0';
                                    trim_spaces(cbuf);
                                    if (cbuf[0]) snprintf(chem, sizeof(chem), "%s", cbuf);
                                }

                                WCHAR wbuf[128];
                                bqi.InformationLevel = BatteryDeviceName;
                                ZeroMemory(wbuf, sizeof(wbuf));
                                if (DeviceIoControl(hb, IOCTL_BATTERY_QUERY_INFORMATION, &bqi, sizeof(bqi), wbuf, sizeof(wbuf) - 2, &bytes, NULL)) {
                                    WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, name, sizeof(name), NULL, NULL);
                                    sanitize_field(name);
                                    trim_spaces(name);
                                }
                                bqi.InformationLevel = BatteryManufactureName;
                                ZeroMemory(wbuf, sizeof(wbuf));
                                if (DeviceIoControl(hb, IOCTL_BATTERY_QUERY_INFORMATION, &bqi, sizeof(bqi), wbuf, sizeof(wbuf) - 2, &bytes, NULL)) {
                                    WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, mfg, sizeof(mfg), NULL, NULL);
                                    sanitize_field(mfg);
                                    trim_spaces(mfg);
                                }
                                bqi.InformationLevel = BatterySerialNumber;
                                ZeroMemory(wbuf, sizeof(wbuf));
                                if (DeviceIoControl(hb, IOCTL_BATTERY_QUERY_INFORMATION, &bqi, sizeof(bqi), wbuf, sizeof(wbuf) - 2, &bytes, NULL)) {
                                    WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, serial, sizeof(serial), NULL, NULL);
                                    sanitize_field(serial);
                                    trim_spaces(serial);
                                }
                                BATTERY_WAIT_STATUS bws;
                                ZeroMemory(&bws, sizeof(bws));
                                bws.BatteryTag = tag;
                                BATTERY_STATUS bs;
                                ZeroMemory(&bs, sizeof(bs));
                                if (DeviceIoControl(hb, IOCTL_BATTERY_QUERY_STATUS, &bws, sizeof(bws), &bs, sizeof(bs), &bytes, NULL)) {
                                    if (bs.Voltage != BATTERY_UNKNOWN_VOLTAGE) voltage_mv = (uint32_t)bs.Voltage;
                                }
                            }
                            CloseHandle(hb);
                        }
                    }
                    free(pdid);
                }
            }
        }
        SetupDiDestroyDeviceInfoList(hdev);
    }

    char tmp[1024];
    snprintf(tmp, sizeof(tmp),
        "present=%d\n"
        "name=%s\n"
        "manufacturer=%s\n"
        "serial=%s\n"
        "chemistry=%s\n"
        "design_mwh=%u\n"
        "full_mwh=%u\n"
        "cycle_count=%u\n"
        "voltage_mv=%u\n"
        "charge_pct=%d\n"
        "power_source=%s\n",
        present, name, mfg, serial, chem,
        design_mwh, full_mwh, cycle_count, voltage_mv,
        charge_pct, power_src);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

/* =========================================================================
 * Live Battery Status Helper (Cached Device Path + IOCTL_BATTERY_QUERY_STATUS)
 * ========================================================================= */

typedef struct {
    int probed;
    int has_path;
    WCHAR dev_path[512];
} CachedBatteryDev;

static CachedBatteryDev g_bat_dev = {0};

static void ensure_battery_device_path(void) {
    if (g_bat_dev.probed) return;
    g_bat_dev.probed = 1;
    HDEVINFO hdev = SetupDiGetClassDevsW(&GUID_DEVCLASS_BATTERY, 0, 0, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hdev == INVALID_HANDLE_VALUE) return;
    SP_DEVICE_INTERFACE_DATA did;
    did.cbSize = sizeof(did);
    if (SetupDiEnumDeviceInterfaces(hdev, 0, &GUID_DEVCLASS_BATTERY, 0, &did)) {
        DWORD req_sz = 0;
        SetupDiGetDeviceInterfaceDetailW(hdev, &did, NULL, 0, &req_sz, NULL);
        if (req_sz > 0) {
            PSP_DEVICE_INTERFACE_DETAIL_DATA_W pdid = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)malloc(req_sz);
            if (pdid) {
                pdid->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
                if (SetupDiGetDeviceInterfaceDetailW(hdev, &did, pdid, req_sz, NULL, NULL)) {
                    wcsncpy(g_bat_dev.dev_path, pdid->DevicePath, 511);
                    g_bat_dev.dev_path[511] = L'\0';
                    g_bat_dev.has_path = 1;
                }
                free(pdid);
            }
        }
    }
    SetupDiDestroyDeviceInfoList(hdev);
}

uint64_t hw_stress_poll_battery_live(uint8_t *buf, size_t cap) {
    int present = 0;
    int ac_online = 1;
    int charging = 0;
    int discharging = 0;
    int charge_pct = -1;
    int64_t os_life_sec = -1;
    uint32_t capacity_mwh = 0;
    uint32_t voltage_mv = 0;
    int32_t rate_mw = 0;
    int has_rate = 0;
    char state_str[48] = "Unknown";

    SYSTEM_POWER_STATUS sps;
    if (GetSystemPowerStatus(&sps)) {
        if (sps.BatteryFlag != 128 && sps.BatteryFlag != 255) {
            present = 1;
            if (sps.BatteryLifePercent <= 100) charge_pct = (int)sps.BatteryLifePercent;
        }
        ac_online = (sps.ACLineStatus == 0) ? 0 : 1;
        if (sps.ACLineStatus == 0) {
            discharging = 1;
            snprintf(state_str, sizeof(state_str), "Discharging");
        } else if (sps.ACLineStatus == 1) {
            if (sps.BatteryFlag & 8) {
                charging = 1;
                snprintf(state_str, sizeof(state_str), "Charging");
            } else {
                snprintf(state_str, sizeof(state_str), "AC Plugged In");
            }
        }
        if (sps.BatteryLifeTime != (DWORD)-1) {
            os_life_sec = (int64_t)sps.BatteryLifeTime;
        }
    }

    ensure_battery_device_path();
    if (g_bat_dev.has_path) {
        HANDLE hb = CreateFileW(g_bat_dev.dev_path, GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, NULL);
        if (hb != INVALID_HANDLE_VALUE) {
            ULONG tag = 0, wait = 0;
            DWORD bytes = 0;
            if (DeviceIoControl(hb, IOCTL_BATTERY_QUERY_TAG, &wait, sizeof(wait), &tag, sizeof(tag), &bytes, NULL) && tag != 0) {
                present = 1;
                BATTERY_WAIT_STATUS bws;
                ZeroMemory(&bws, sizeof(bws));
                bws.BatteryTag = tag;
                BATTERY_STATUS bs;
                ZeroMemory(&bs, sizeof(bs));
                if (DeviceIoControl(hb, IOCTL_BATTERY_QUERY_STATUS, &bws, sizeof(bws), &bs, sizeof(bs), &bytes, NULL)) {
                    if (bs.Capacity != BATTERY_UNKNOWN_CAPACITY) capacity_mwh = (uint32_t)bs.Capacity;
                    if (bs.Voltage != BATTERY_UNKNOWN_VOLTAGE) voltage_mv = (uint32_t)bs.Voltage;
                    if (bs.Rate != (LONG)BATTERY_UNKNOWN_RATE) {
                        rate_mw = (int32_t)bs.Rate;
                        has_rate = 1;
                    }
                    if (bs.PowerState & BATTERY_CHARGING) {
                        charging = 1;
                        discharging = 0;
                        ac_online = 1;
                        snprintf(state_str, sizeof(state_str), "Charging");
                    } else if (bs.PowerState & BATTERY_DISCHARGING) {
                        discharging = 1;
                        charging = 0;
                        ac_online = 0;
                        snprintf(state_str, sizeof(state_str), "Discharging");
                    } else if (bs.PowerState & BATTERY_POWER_ON_LINE) {
                        ac_online = 1;
                        charging = 0;
                        discharging = 0;
                        snprintf(state_str, sizeof(state_str), "AC Idle (Full)");
                    }
                }
            }
            CloseHandle(hb);
        }
    }

    char tmp[512];
    snprintf(tmp, sizeof(tmp),
        "present=%d\n"
        "ac_online=%d\n"
        "charging=%d\n"
        "discharging=%d\n"
        "charge_pct=%d\n"
        "capacity_mwh=%u\n"
        "voltage_mv=%u\n"
        "rate_mw=%d\n"
        "has_rate=%d\n"
        "os_life_sec=%lld\n"
        "state=%s\n",
        present, ac_online, charging, discharging, charge_pct,
        capacity_mwh, voltage_mv, rate_mw, has_rate,
        (long long)os_life_sec, state_str);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

/* =========================================================================
 * Native Windows Telemetry Providers (PDH + NVMe IOCTL + Dynamic NVML)
 * ========================================================================= */

typedef struct {
    int initialized;
    PDH_HQUERY query;
    PDH_HCOUNTER c_cpu_perf;
    PDH_HCOUNTER c_disk_time;
    PDH_HCOUNTER c_disk_read;
    PDH_HCOUNTER c_disk_write;
    PDH_HCOUNTER c_gpu_util;
    PDH_HCOUNTER c_thermal;
    uint32_t base_mhz;
    int collected_once;
} NativePdhState;

static NativePdhState g_pdh = {0};

static void init_native_pdh(void) {
    if (g_pdh.initialized) return;
    g_pdh.initialized = 1;
    DWORD mhz = 0;
    if (reg_read_dword(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "~MHz", &mhz)) {
        g_pdh.base_mhz = (uint32_t)mhz;
    }
    if (PdhOpenQueryA(NULL, 0, &g_pdh.query) != ERROR_SUCCESS) {
        g_pdh.query = NULL;
        return;
    }
    PdhAddEnglishCounterA(g_pdh.query, "\\Processor Information(_Total)\\% Processor Performance", 0, &g_pdh.c_cpu_perf);
    PdhAddEnglishCounterA(g_pdh.query, "\\PhysicalDisk(_Total)\\% Disk Time", 0, &g_pdh.c_disk_time);
    PdhAddEnglishCounterA(g_pdh.query, "\\PhysicalDisk(_Total)\\Disk Read Bytes/sec", 0, &g_pdh.c_disk_read);
    PdhAddEnglishCounterA(g_pdh.query, "\\PhysicalDisk(_Total)\\Disk Write Bytes/sec", 0, &g_pdh.c_disk_write);
    PdhAddEnglishCounterA(g_pdh.query, "\\GPU Engine(*)\\Utilization Percentage", 0, &g_pdh.c_gpu_util);
    PdhAddEnglishCounterA(g_pdh.query, "\\Thermal Zone Information(*)\\High Precision Temperature", 0, &g_pdh.c_thermal);
    PdhCollectQueryData(g_pdh.query);
    g_pdh.collected_once = 1;
}

static int pdh_read_double(PDH_HCOUNTER ctr, double *out) {
    if (!ctr) return 0;
    PDH_FMT_COUNTERVALUE v;
    if (PdhGetFormattedCounterValue(ctr, PDH_FMT_DOUBLE, NULL, &v) == ERROR_SUCCESS &&
        (v.CStatus == PDH_CSTATUS_VALID_DATA || v.CStatus == PDH_CSTATUS_NEW_DATA)) {
        if (isfinite(v.doubleValue)) {
            *out = v.doubleValue;
            return 1;
        }
    }
    return 0;
}

static int pdh_read_array_sum_or_max(PDH_HCOUNTER ctr, int take_max, double *out) {
    if (!ctr) return 0;
    DWORD buf_sz = 0;
    DWORD item_cnt = 0;
    PDH_STATUS st = PdhGetFormattedCounterArrayA(ctr, PDH_FMT_DOUBLE, &buf_sz, &item_cnt, NULL);
    if (st != (PDH_STATUS)PDH_MORE_DATA || buf_sz == 0) return 0;
    PDH_FMT_COUNTERVALUE_ITEM_A *items = (PDH_FMT_COUNTERVALUE_ITEM_A *)malloc(buf_sz);
    if (!items) return 0;
    int ok = 0;
    if (PdhGetFormattedCounterArrayA(ctr, PDH_FMT_DOUBLE, &buf_sz, &item_cnt, items) == ERROR_SUCCESS) {
        double acc = 0.0;
        int found = 0;
        for (DWORD i = 0; i < item_cnt; i++) {
            DWORD cs = items[i].FmtValue.CStatus;
            if (cs == PDH_CSTATUS_VALID_DATA || cs == PDH_CSTATUS_NEW_DATA) {
                double val = items[i].FmtValue.doubleValue;
                if (isfinite(val)) {
                    if (!found) {
                        acc = val;
                        found = 1;
                    } else if (take_max) {
                        if (val > acc) acc = val;
                    } else {
                        acc += val;
                    }
                }
            }
        }
        if (found) {
            *out = acc;
            ok = 1;
        }
    }
    free(items);
    return ok;
}

/* Native NVMe / Storage Device Temperature via IOCTL_STORAGE_QUERY_PROPERTY (ID 49) */
static int query_native_nvme_temp_c(double *temp_out) {
    const char *paths[2] = { "\\\\.\\PhysicalDrive0", "\\\\.\\C:" };
    for (int p = 0; p < 2; p++) {
        HANDLE h = CreateFileA(paths[p], 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileA(paths[p], GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        }
        if (h == INVALID_HANDLE_VALUE) continue;

        STORAGE_PROPERTY_QUERY q;
        ZeroMemory(&q, sizeof(q));
        q.PropertyId = (STORAGE_PROPERTY_ID)49; /* StorageDeviceTemperatureProperty */
        q.QueryType = PropertyStandardQuery;

        uint8_t out_buf[512];
        ZeroMemory(out_buf, sizeof(out_buf));
        DWORD bytes = 0;
        BOOL ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), out_buf, sizeof(out_buf), &bytes, NULL);
        CloseHandle(h);
        if (ok && bytes >= sizeof(STORAGE_TEMPERATURE_DATA_DESCRIPTOR)) {
            STORAGE_TEMPERATURE_DATA_DESCRIPTOR *desc = (STORAGE_TEMPERATURE_DATA_DESCRIPTOR *)out_buf;
            if (desc->InfoCount > 0) {
                int16_t t = desc->TemperatureInfo[0].Temperature;
                if (t > -40 && t < 150) {
                    *temp_out = (double)t;
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* Dynamic NVIDIA NVML (zero hard dependency; loads nvml.dll only if present) */
typedef int (*nvmlInit_fn)(void);
typedef int (*nvmlDeviceGetHandleByIndex_fn)(unsigned int, void **);
typedef int (*nvmlDeviceGetTemperature_fn)(void *, unsigned int, unsigned int *);
typedef int (*nvmlDeviceGetFanSpeed_fn)(void *, unsigned int *);
typedef int (*nvmlDeviceGetPowerUsage_fn)(void *, unsigned int *);
typedef int (*nvmlDeviceGetClockInfo_fn)(void *, unsigned int, unsigned int *);
typedef struct { unsigned int gpu; unsigned int memory; } NvmlUtil;
typedef int (*nvmlDeviceGetUtilizationRates_fn)(void *, NvmlUtil *);

typedef struct {
    int tried;
    int available;
    void *dev;
    nvmlDeviceGetTemperature_fn get_temp;
    nvmlDeviceGetFanSpeed_fn get_fan;
    nvmlDeviceGetPowerUsage_fn get_power;
    nvmlDeviceGetClockInfo_fn get_clock;
    nvmlDeviceGetUtilizationRates_fn get_util;
} NativeNvmlState;

static NativeNvmlState g_nvml = {0};

static void init_native_nvml(void) {
    if (g_nvml.tried) return;
    g_nvml.tried = 1;
    HMODULE mod = LoadLibraryA("nvml.dll");
    if (!mod) return;
    nvmlInit_fn init_fn = (nvmlInit_fn)GetProcAddress(mod, "nvmlInit_v2");
    if (!init_fn) init_fn = (nvmlInit_fn)GetProcAddress(mod, "nvmlInit");
    nvmlDeviceGetHandleByIndex_fn get_dev = (nvmlDeviceGetHandleByIndex_fn)GetProcAddress(mod, "nvmlDeviceGetHandleByIndex_v2");
    if (!get_dev) get_dev = (nvmlDeviceGetHandleByIndex_fn)GetProcAddress(mod, "nvmlDeviceGetHandleByIndex");
    if (!init_fn || !get_dev) return;
    if (init_fn() != 0) return;
    void *dev = NULL;
    if (get_dev(0, &dev) != 0 || !dev) return;
    g_nvml.dev = dev;
    g_nvml.get_temp = (nvmlDeviceGetTemperature_fn)GetProcAddress(mod, "nvmlDeviceGetTemperature");
    g_nvml.get_fan = (nvmlDeviceGetFanSpeed_fn)GetProcAddress(mod, "nvmlDeviceGetFanSpeed");
    g_nvml.get_power = (nvmlDeviceGetPowerUsage_fn)GetProcAddress(mod, "nvmlDeviceGetPowerUsage");
    g_nvml.get_clock = (nvmlDeviceGetClockInfo_fn)GetProcAddress(mod, "nvmlDeviceGetClockInfo");
    g_nvml.get_util = (nvmlDeviceGetUtilizationRates_fn)GetProcAddress(mod, "nvmlDeviceGetUtilizationRates");
    g_nvml.available = 1;
}

static size_t append_sens_line(uint8_t *buf, size_t cap, size_t pos,
                               uint32_t rtype, const char *sname, const char *lbl, const char *unit,
                               double val, double vmin, double vmax) {
    char line[512];
    int n = snprintf(line, sizeof(line), "SENS\t%u\t%s\t%s\t%s\t%.2f\t%.2f\t%.2f\n",
                     rtype, sname, lbl, unit, val, vmin, vmax);
    if (n > 0 && pos + (size_t)n < cap) {
        memcpy(buf + pos, line, (size_t)n);
        pos += (size_t)n;
    }
    return pos;
}

/* =========================================================================
 * Tracked Sensor Min/Max + PawnIO Ring-0 Engine (IntelMSR, DellSMM, AMD, PCH)
 * ========================================================================= */

typedef struct {
    char key[160];
    double vmin;
    double vmax;
} SensorMinMax;

static SensorMinMax g_smm_track[192];
static int g_smm_track_count = 0;

static size_t append_sens_tracked(uint8_t *buf, size_t cap, size_t pos,
                                  uint32_t rtype, const char *sname, const char *lbl, const char *unit,
                                  double val) {
    if (!isfinite(val)) return pos;
    char key[160];
    snprintf(key, sizeof(key), "%s|%s", sname, lbl);
    double vmin = val, vmax = val;
    int found = 0;
    for (int i = 0; i < g_smm_track_count; i++) {
        if (strcmp(g_smm_track[i].key, key) == 0) {
            if (val < g_smm_track[i].vmin) g_smm_track[i].vmin = val;
            if (val > g_smm_track[i].vmax) g_smm_track[i].vmax = val;
            vmin = g_smm_track[i].vmin;
            vmax = g_smm_track[i].vmax;
            found = 1;
            break;
        }
    }
    if (!found && g_smm_track_count < 192) {
        snprintf(g_smm_track[g_smm_track_count].key, sizeof(g_smm_track[0].key), "%s", key);
        g_smm_track[g_smm_track_count].vmin = val;
        g_smm_track[g_smm_track_count].vmax = val;
        g_smm_track_count++;
    }
    return append_sens_line(buf, cap, pos, rtype, sname, lbl, unit, val, vmin, vmax);
}

typedef HRESULT (STDAPICALLTYPE *pawnio_version_fn)(PULONG);
typedef HRESULT (STDAPICALLTYPE *pawnio_open_fn)(PHANDLE);
typedef HRESULT (STDAPICALLTYPE *pawnio_load_fn)(HANDLE, const UCHAR *, SIZE_T);
typedef HRESULT (STDAPICALLTYPE *pawnio_execute_fn)(HANDLE, PCSTR, const ULONG64 *, SIZE_T, PULONG64, SIZE_T, PSIZE_T);
typedef HRESULT (STDAPICALLTYPE *pawnio_close_fn)(HANDLE);

typedef struct {
    int initialized;
    int dll_loaded;
    int status_code; /* 0=not_found, 1=connected, 2=needs_admin, 3=error */
    ULONG version;
    HRESULT last_hr;
    char dll_path[512];

    HMODULE mod;
    pawnio_version_fn fn_version;
    pawnio_open_fn fn_open;
    pawnio_load_fn fn_load;
    pawnio_execute_fn fn_execute;
    pawnio_close_fn fn_close;

    HANDLE h_intel;
    HANDLE h_pch;
    HANDLE h_dell;
    HANDLE h_amd;

    /* Physical core topology for per-core MSR reads */
    int core_count;
    GROUP_AFFINITY core_aff[64];

    /* Intel MSR cached constants + RAPL energy accumulators */
    double intel_tjmax;
    double intel_energy_unit;
    int intel_rapl_init;
    uint32_t prev_pkg_energy;
    uint32_t prev_pp0_energy;
    uint32_t prev_pp1_energy;
    double prev_rapl_t;

    /* AMD RAPL accumulators */
    double amd_energy_unit;
    int amd_rapl_init;
    uint32_t prev_amd_energy;
    double prev_amd_t;
} PawnIoEngine;

static PawnIoEngine g_pio = {0};

static void pio_close_handles(void) {
    if (g_pio.fn_close) {
        if (g_pio.h_intel) { g_pio.fn_close(g_pio.h_intel); g_pio.h_intel = NULL; }
        if (g_pio.h_pch)   { g_pio.fn_close(g_pio.h_pch);   g_pio.h_pch = NULL; }
        if (g_pio.h_dell)  { g_pio.fn_close(g_pio.h_dell);  g_pio.h_dell = NULL; }
        if (g_pio.h_amd)   { g_pio.fn_close(g_pio.h_amd);   g_pio.h_amd = NULL; }
    }
}

static void pio_discover_cores(void) {
    if (g_pio.core_count > 0) return;
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len);
    if (len > 0) {
        uint8_t *buf = (uint8_t *)malloc(len);
        if (buf) {
            if (GetLogicalProcessorInformationEx(RelationProcessorCore, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf, &len)) {
                DWORD off = 0;
                while (off < len && g_pio.core_count < 64) {
                    PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX info = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf + off);
                    if (info->Relationship == RelationProcessorCore && info->Processor.GroupCount > 0) {
                        GROUP_AFFINITY ga = info->Processor.GroupMask[0];
                        /* Pick the lowest set bit (first thread of this physical core) */
                        KAFFINITY lowest = ga.Mask & (~ga.Mask + 1);
                        if (lowest != 0) {
                            ga.Mask = lowest;
                            g_pio.core_aff[g_pio.core_count++] = ga;
                        }
                    }
                    if (info->Size == 0) break;
                    off += info->Size;
                }
            }
            free(buf);
        }
    }
    if (g_pio.core_count == 0) {
        g_pio.core_count = 1;
        ZeroMemory(&g_pio.core_aff[0], sizeof(GROUP_AFFINITY));
        g_pio.core_aff[0].Mask = 1;
    }
}

static int pio_load_dll(void) {
    if (g_pio.dll_loaded) return 1;
    char exe_dir[512] = "";
    char cand_exe[560] = "";
    DWORD elen = GetModuleFileNameA(NULL, exe_dir, sizeof(exe_dir));
    if (elen > 0 && elen < sizeof(exe_dir)) {
        char *sl = strrchr(exe_dir, '\\');
        if (sl) *sl = '\0';
        snprintf(cand_exe, sizeof(cand_exe), "%s\\PawnIOLib.dll", exe_dir);
    }

    const char *cands[4] = {
        cand_exe[0] ? cand_exe : NULL,
        "C:\\Program Files\\PawnIO\\PawnIOLib.dll",
        "PawnIOLib.dll",
        NULL
    };
    HMODULE h = NULL;
    for (int i = 0; i < 3; i++) {
        if (!cands[i]) continue;
        h = LoadLibraryA(cands[i]);
        if (h) {
            snprintf(g_pio.dll_path, sizeof(g_pio.dll_path), "%s", cands[i]);
            break;
        }
    }
    if (!h) return 0;

    g_pio.mod = h;
    g_pio.fn_version = (pawnio_version_fn)GetProcAddress(h, "pawnio_version");
    g_pio.fn_open    = (pawnio_open_fn)GetProcAddress(h, "pawnio_open");
    g_pio.fn_load    = (pawnio_load_fn)GetProcAddress(h, "pawnio_load");
    g_pio.fn_execute = (pawnio_execute_fn)GetProcAddress(h, "pawnio_execute");
    g_pio.fn_close   = (pawnio_close_fn)GetProcAddress(h, "pawnio_close");
    if (!g_pio.fn_open || !g_pio.fn_load || !g_pio.fn_execute || !g_pio.fn_close) {
        return 0;
    }
    if (g_pio.fn_version) {
        ULONG v = 0;
        if (SUCCEEDED(g_pio.fn_version(&v))) g_pio.version = v;
    }
    g_pio.dll_loaded = 1;
    return 1;
}

static HANDLE pio_open_module(const uint8_t *blob, size_t sz, HRESULT *open_hr_out) {
    HANDLE h = NULL;
    HRESULT hr = g_pio.fn_open(&h);
    if (open_hr_out) *open_hr_out = hr;
    if (FAILED(hr) || !h) return NULL;
    HRESULT lhr = g_pio.fn_load(h, (const UCHAR *)blob, (SIZE_T)sz);
    if (FAILED(lhr)) {
        g_pio.fn_close(h);
        return NULL;
    }
    return h;
}

static int pio_read_msr_h(HANDLE h, uint32_t msr, uint64_t *val_out) {
    if (!h || !g_pio.fn_execute) return 0;
    ULONG64 in_v[1] = { (ULONG64)msr };
    ULONG64 out_v[1] = { 0 };
    SIZE_T rsz = 0;
    HRESULT hr = g_pio.fn_execute(h, "ioctl_read_msr", in_v, 1, out_v, 1, &rsz);
    if (SUCCEEDED(hr) && rsz >= 1) {
        *val_out = (uint64_t)out_v[0];
        return 1;
    }
    return 0;
}

static int pio_read_msr_core(HANDLE h, int core_idx, uint32_t msr, uint64_t *val_out) {
    if (core_idx < 0 || core_idx >= g_pio.core_count) return pio_read_msr_h(h, msr, val_out);
    GROUP_AFFINITY prev;
    BOOL pinned = SetThreadGroupAffinity(GetCurrentThread(), &g_pio.core_aff[core_idx], &prev);
    int ok = pio_read_msr_h(h, msr, val_out);
    if (pinned) SetThreadGroupAffinity(GetCurrentThread(), &prev, NULL);
    return ok;
}

static int pio_dell_smm(uint32_t eax, uint32_t ebx, uint32_t *out_eax) {
    if (!g_pio.h_dell || !g_pio.fn_execute) return 0;
    ULONG64 in_r[6] = { (ULONG64)eax, 0, 0, (ULONG64)ebx, 0, 0 };
    ULONG64 out_r[6] = { 0, 0, 0, 0, 0, 0 };
    SIZE_T rsz = 0;
    HRESULT hr = g_pio.fn_execute(g_pio.h_dell, "ioctl_query_smm", in_r, 6, out_r, 6, &rsz);
    if (SUCCEEDED(hr) && rsz >= 1) {
        *out_eax = (uint32_t)(out_r[0] & 0xFFFFFFFFu);
        return 1;
    }
    return 0;
}

static void init_pawnio_engine(int force_retry) {
    if (g_pio.initialized && !force_retry) return;
    if (force_retry) {
        pio_close_handles();
        g_pio.intel_rapl_init = 0;
        g_pio.amd_rapl_init = 0;
    }
    g_pio.initialized = 1;
    pio_discover_cores();

    if (!pio_load_dll()) {
        g_pio.status_code = 0; /* not_found */
        g_pio.last_hr = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        return;
    }

    /* Probe driver access first */
    HANDLE probe = NULL;
    HRESULT hr = g_pio.fn_open(&probe);
    g_pio.last_hr = hr;
    if (FAILED(hr) || !probe) {
        if (hr == (HRESULT)0x80070005 || hr == E_ACCESSDENIED) {
            g_pio.status_code = 2; /* needs_admin */
        } else if (hr == (HRESULT)0x80070002 || hr == (HRESULT)0x80070003) {
            g_pio.status_code = 0; /* not_found */
        } else {
            g_pio.status_code = 3; /* error */
        }
        return;
    }
    g_pio.fn_close(probe);

    /* Load hardware modules applicable to this machine (incompatible modules cleanly return NULL) */
    g_pio.h_intel = pio_open_module(k_pawnio_intel_msr, sizeof(k_pawnio_intel_msr), NULL);
    g_pio.h_pch   = pio_open_module(k_pawnio_intel_pch, sizeof(k_pawnio_intel_pch), NULL);
    g_pio.h_dell  = pio_open_module(k_pawnio_dell_smm,  sizeof(k_pawnio_dell_smm),  NULL);
    g_pio.h_amd   = pio_open_module(k_pawnio_amd_fam17, sizeof(k_pawnio_amd_fam17), NULL);

    if (g_pio.h_intel) {
        g_pio.intel_tjmax = 100.0;
        uint64_t tgt = 0;
        if (pio_read_msr_h(g_pio.h_intel, 0x1A2u, &tgt)) {
            uint32_t tj = (uint32_t)((tgt >> 16) & 0xFFu);
            if (tj >= 60u && tj <= 125u) g_pio.intel_tjmax = (double)tj;
        }
        g_pio.intel_energy_unit = 1.0 / 16384.0;
        uint64_t ru = 0;
        if (pio_read_msr_h(g_pio.h_intel, 0x606u, &ru)) {
            uint32_t esu = (uint32_t)((ru >> 8) & 0x1Fu);
            if (esu < 31u) g_pio.intel_energy_unit = 1.0 / (double)(1ULL << esu);
        }
    }
    if (g_pio.h_amd) {
        g_pio.amd_energy_unit = 1.0 / 65536.0;
        uint64_t ru = 0;
        if (pio_read_msr_h(g_pio.h_amd, 0xC0010299u, &ru)) {
            uint32_t esu = (uint32_t)((ru >> 8) & 0x1Fu);
            if (esu < 31u) g_pio.amd_energy_unit = 1.0 / (double)(1ULL << esu);
        }
    }

    if (g_pio.h_intel || g_pio.h_amd || g_pio.h_dell || g_pio.h_pch) {
        g_pio.status_code = 1; /* connected */
    } else {
        g_pio.status_code = 3; /* error */
    }
}

/* =========================================================================
 * Live Telemetry (PawnIO Ring-0 + Native Windows PDH / NVMe / NVML / OS)
 * ========================================================================= */

static uint64_t g_prev_idle = 0;
static uint64_t g_prev_kernel = 0;
static uint64_t g_prev_user = 0;
static int g_have_prev_cpu = 0;

static uint64_t ft_to_u64(FILETIME ft) {
    return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
}

static double sample_windows_cpu_pct(void) {
    FILETIME f_idle, f_kernel, f_user;
    if (!GetSystemTimes(&f_idle, &f_kernel, &f_user)) return 0.0;
    uint64_t idle = ft_to_u64(f_idle);
    uint64_t kernel = ft_to_u64(f_kernel);
    uint64_t user = ft_to_u64(f_user);
    double pct = 0.0;
    if (g_have_prev_cpu) {
        uint64_t d_idle = idle - g_prev_idle;
        uint64_t d_sys = (kernel - g_prev_kernel) + (user - g_prev_user);
        if (d_sys > 0 && d_sys >= d_idle) {
            pct = (double)(d_sys - d_idle) * 100.0 / (double)d_sys;
        }
    }
    g_prev_idle = idle;
    g_prev_kernel = kernel;
    g_prev_user = user;
    g_have_prev_cpu = 1;
    if (pct < 0.0) pct = 0.0;
    if (pct > 100.0) pct = 100.0;
    return pct;
}

uint64_t hw_stress_poll_telemetry(uint8_t *buf, size_t cap) {
    double win_cpu = sample_windows_cpu_pct();

    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    double ram_load = 0.0;
    uint64_t avail_mb = 0;
    if (GlobalMemoryStatusEx(&ms)) {
        ram_load = (double)ms.dwMemoryLoad;
        avail_mb = (uint64_t)(ms.ullAvailPhys / (1024ULL * 1024ULL));
    }

    int bat_pct = -1;
    int ac_online = 1;
    SYSTEM_POWER_STATUS sps;
    if (GetSystemPowerStatus(&sps)) {
        if (sps.BatteryFlag != 128 && sps.BatteryFlag != 255 && sps.BatteryLifePercent <= 100) {
            bat_pct = (int)sps.BatteryLifePercent;
        }
        ac_online = (sps.ACLineStatus == 0) ? 0 : 1;
    }

    SYSTEMTIME st;
    GetLocalTime(&st);
    char hhmmss[16];
    snprintf(hhmmss, sizeof(hhmmss), "%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);

    init_pawnio_engine(0);
    int ring0_ok = (g_pio.status_code == 1) ? 1 : 0;

    size_t pos = 0;
    char line[512];
    snprintf(line, sizeof(line), "META\t%d\t%.1f\t%.1f\t%llu\t%d\t%d\t%s\n",
             ring0_ok, win_cpu, ram_load, (unsigned long long)avail_mb, bat_pct, ac_online, hhmmss);
    pos = append_str(buf, cap, pos, line);

    int has_ring0_cpu_temp = 0;

    /* 1. PawnIO Intel MSRs (Per-Core DTS Temps, Package Temp, Clocks, VIDs, RAPL Watts, Throttling) */
    if (g_pio.h_intel) {
        double max_core_t = -999.0;
        int any_throttled = 0;
        uint64_t v = 0;

        for (int c = 0; c < g_pio.core_count; c++) {
            char lbl[64];
            if (pio_read_msr_core(g_pio.h_intel, c, 0x19Cu, &v)) {
                if (v & 0x80000000ULL) {
                    uint32_t dist = (uint32_t)((v >> 16) & 0x7Fu);
                    double ct = g_pio.intel_tjmax - (double)dist;
                    if (ct > 0.0 && ct < 130.0) {
                        snprintf(lbl, sizeof(lbl), "Core %d", c);
                        pos = append_sens_tracked(buf, cap, pos, 1, "PawnIO IntelMSR", lbl, "C", ct);
                        if (ct > max_core_t) max_core_t = ct;
                        has_ring0_cpu_temp = 1;
                    }
                }
                if ((v & 1ULL) || (v & 4ULL)) any_throttled = 1;
            }
            if (pio_read_msr_core(g_pio.h_intel, c, 0x198u, &v)) {
                uint32_t ratio = (uint32_t)((v >> 8) & 0xFFu);
                if (ratio > 0u && ratio < 120u) {
                    double mhz = (double)ratio * 100.0;
                    snprintf(lbl, sizeof(lbl), "Core %d Clock", c);
                    pos = append_sens_tracked(buf, cap, pos, 6, "PawnIO IntelMSR", lbl, "MHz", mhz);
                }
                uint32_t vid_raw = (uint32_t)((v >> 32) & 0xFFFFu);
                if (vid_raw > 1000u && vid_raw < 20000u) {
                    double vid = (double)vid_raw / 8192.0;
                    snprintf(lbl, sizeof(lbl), "Core %d VID", c);
                    pos = append_sens_tracked(buf, cap, pos, 2, "PawnIO IntelMSR", lbl, "V", vid);
                }
            }
        }

        if (pio_read_msr_h(g_pio.h_intel, 0x1B1u, &v)) {
            uint32_t dist = (uint32_t)((v >> 16) & 0x7Fu);
            double pkgt = g_pio.intel_tjmax - (double)dist;
            if (pkgt > 0.0 && pkgt < 130.0) {
                pos = append_sens_tracked(buf, cap, pos, 1, "PawnIO IntelMSR", "CPU Package", "C", pkgt);
                has_ring0_cpu_temp = 1;
            }
            if ((v & 1ULL) || (v & 4ULL)) any_throttled = 1;
        }
        if (max_core_t > 0.0) {
            pos = append_sens_tracked(buf, cap, pos, 1, "PawnIO IntelMSR", "Core Max", "C", max_core_t);
        }

        int pwr_lim = 0;
        if (pio_read_msr_h(g_pio.h_intel, 0x64Fu, &v)) {
            if ((v & 1ULL) || (v & 2ULL)) any_throttled = 1;
            if ((v & (1ULL << 10)) || (v & (1ULL << 11))) pwr_lim = 1;
        }
        pos = append_sens_tracked(buf, cap, pos, 8, "PawnIO IntelMSR", "Thermal Throttling", "Yes/No", any_throttled ? 1.0 : 0.0);
        pos = append_sens_tracked(buf, cap, pos, 8, "PawnIO IntelMSR", "Power Limit Exceeded", "Yes/No", pwr_lim ? 1.0 : 0.0);

        /* Intel RAPL Package / IA Cores / IGPU Power (W) */
        double tnow = now_sec();
        uint64_t e_pkg = 0, e_pp0 = 0, e_pp1 = 0;
        int ok_pkg = pio_read_msr_h(g_pio.h_intel, 0x611u, &e_pkg);
        int ok_pp0 = pio_read_msr_h(g_pio.h_intel, 0x639u, &e_pp0);
        int ok_pp1 = pio_read_msr_h(g_pio.h_intel, 0x641u, &e_pp1);
        if (ok_pkg) {
            uint32_t cur_pkg = (uint32_t)(e_pkg & 0xFFFFFFFFu);
            uint32_t cur_pp0 = (uint32_t)(e_pp0 & 0xFFFFFFFFu);
            uint32_t cur_pp1 = (uint32_t)(e_pp1 & 0xFFFFFFFFu);
            if (g_pio.intel_rapl_init) {
                double dt = tnow - g_pio.prev_rapl_t;
                if (dt > 0.05 && dt < 30.0) {
                    double pkg_w = (double)(cur_pkg - g_pio.prev_pkg_energy) * g_pio.intel_energy_unit / dt;
                    if (pkg_w >= 0.0 && pkg_w < 400.0) {
                        pos = append_sens_tracked(buf, cap, pos, 5, "PawnIO IntelMSR", "CPU Package Power", "W", pkg_w);
                    }
                    if (ok_pp0) {
                        double pp0_w = (double)(cur_pp0 - g_pio.prev_pp0_energy) * g_pio.intel_energy_unit / dt;
                        if (pp0_w >= 0.0 && pp0_w < 400.0) {
                            pos = append_sens_tracked(buf, cap, pos, 5, "PawnIO IntelMSR", "IA Cores Power", "W", pp0_w);
                        }
                    }
                    if (ok_pp1) {
                        double pp1_w = (double)(cur_pp1 - g_pio.prev_pp1_energy) * g_pio.intel_energy_unit / dt;
                        if (pp1_w >= 0.0 && pp1_w < 200.0) {
                            pos = append_sens_tracked(buf, cap, pos, 5, "PawnIO IntelMSR", "IGPU Power", "W", pp1_w);
                        }
                    }
                }
            }
            g_pio.prev_pkg_energy = cur_pkg;
            g_pio.prev_pp0_energy = cur_pp0;
            g_pio.prev_pp1_energy = cur_pp1;
            g_pio.prev_rapl_t = tnow;
            g_pio.intel_rapl_init = 1;
        }
    }

    /* 2. PawnIO Intel PCH Thermal */
    if (g_pio.h_pch && g_pio.fn_execute) {
        ULONG64 out_v[2] = { 0, 0 };
        SIZE_T rsz = 0;
        if (SUCCEEDED(g_pio.fn_execute(g_pio.h_pch, "ioctl_read_raw", NULL, 0, out_v, 2, &rsz)) && rsz >= 2) {
            uint32_t raw = (uint32_t)(out_v[0] & 0xFFFFFFFFu);
            uint32_t route = (uint32_t)(out_v[1] & 0xFFFFFFFFu);
            double pch_c = -1.0;
            if (route == 1u) {
                pch_c = (double)(raw & 0xFFu) * 0.5 - 50.0;
            } else if (route == 2u) {
                uint32_t v8 = raw & 0xFFu;
                if (v8 > 5u && v8 < 125u) pch_c = (double)v8;
            }
            if (pch_c > 5.0 && pch_c < 125.0) {
                pos = append_sens_tracked(buf, cap, pos, 1, "PawnIO IntelPCH", "PCH Temperature", "C", pch_c);
            }
        }
    }

    /* 3. PawnIO AMD Family 17h-1Ah (Ryzen Tctl/Tdie + Package Power) */
    if (g_pio.h_amd && g_pio.fn_execute) {
        ULONG64 smn_in[1] = { 0x00059800ULL };
        ULONG64 smn_out[1] = { 0 };
        SIZE_T rsz = 0;
        if (SUCCEEDED(g_pio.fn_execute(g_pio.h_amd, "ioctl_read_smn", smn_in, 1, smn_out, 1, &rsz)) && rsz >= 1) {
            uint32_t raw = (uint32_t)(smn_out[0] & 0xFFFFFFFFu);
            double t = (double)((raw >> 21) & 0x7FFu) * 0.125;
            if (raw & (1u << 19)) t -= 49.0;
            if (t > 5.0 && t < 130.0) {
                pos = append_sens_tracked(buf, cap, pos, 1, "PawnIO AMD", "CPU (Tctl/Tdie)", "C", t);
                has_ring0_cpu_temp = 1;
            }
        }
        uint64_t e_amd = 0;
        if (pio_read_msr_h(g_pio.h_amd, 0xC001029Bu, &e_amd)) {
            double tnow = now_sec();
            uint32_t cur_e = (uint32_t)(e_amd & 0xFFFFFFFFu);
            if (g_pio.amd_rapl_init) {
                double dt = tnow - g_pio.prev_amd_t;
                if (dt > 0.05 && dt < 30.0) {
                    double pw = (double)(cur_e - g_pio.prev_amd_energy) * g_pio.amd_energy_unit / dt;
                    if (pw >= 0.0 && pw < 400.0) {
                        pos = append_sens_tracked(buf, cap, pos, 5, "PawnIO AMD", "CPU Package Power", "W", pw);
                    }
                }
            }
            g_pio.prev_amd_energy = cur_e;
            g_pio.prev_amd_t = tnow;
            g_pio.amd_rapl_init = 1;
        }
    }

    /* 4. PawnIO Dell SMM (Fan RPM + Dell Board Thermal Sensors) */
    if (g_pio.h_dell) {
        for (uint32_t f = 0; f < 3; f++) {
            uint32_t rpm_raw = 0;
            if (pio_dell_smm(0x02A3u, f, &rpm_raw)) {
                uint32_t rpm = rpm_raw & 0xFFFFu;
                if (rpm != 0xFFFFu && rpm <= 15000u) {
                    uint32_t ftype = 0xFFFFu;
                    (void)pio_dell_smm(0x03A3u, f, &ftype);
                    uint32_t ft = ftype & 0xFFu;
                    char flbl[48];
                    if (ft == 0u || ft == 0x10u) snprintf(flbl, sizeof(flbl), "CPU Fan %u", f + 1u);
                    else if (ft == 1u) snprintf(flbl, sizeof(flbl), "System Fan %u", f + 1u);
                    else if (ft == 2u) snprintf(flbl, sizeof(flbl), "GPU Fan %u", f + 1u);
                    else snprintf(flbl, sizeof(flbl), "Chassis Fan %u", f + 1u);
                    pos = append_sens_tracked(buf, cap, pos, 3, "PawnIO DellSMM", flbl, "RPM", (double)rpm);
                }
            }
        }
        for (uint32_t s = 0; s < 5; s++) {
            uint32_t traw = 0;
            if (pio_dell_smm(0x10A3u, s, &traw)) {
                uint32_t tc = traw & 0xFFu;
                if (tc > 5u && tc < 125u && tc != 0x99u) {
                    uint32_t stype = 0xFFu;
                    (void)pio_dell_smm(0x11A3u, s, &stype);
                    uint32_t st0 = stype & 0xFFu;
                    char tlbl[48];
                    if (st0 == 0u) snprintf(tlbl, sizeof(tlbl), "Dell EC CPU");
                    else if (st0 == 1u) snprintf(tlbl, sizeof(tlbl), "Dell EC GPU");
                    else if (st0 == 2u) snprintf(tlbl, sizeof(tlbl), "Dell EC SODIMM");
                    else if (st0 == 4u) snprintf(tlbl, sizeof(tlbl), "Dell EC Ambient");
                    else snprintf(tlbl, sizeof(tlbl), "Dell EC Sensor %u", s);
                    pos = append_sens_tracked(buf, cap, pos, 1, "PawnIO DellSMM", tlbl, "C", (double)tc);
                }
            }
        }
    }

    /* 5. Always collect Native Windows PDH + NVMe IOCTL + NVML sensors */
    init_native_pdh();
    init_native_nvml();

    double pdh_cpu_perf = 0.0, pdh_disk_time = 0.0, pdh_disk_r = 0.0, pdh_disk_w = 0.0;
    double pdh_gpu_util = 0.0, pdh_thermal_dk = 0.0;
    int has_cpu_perf = 0, has_disk_time = 0, has_disk_r = 0, has_disk_w = 0;
    int has_gpu_util = 0, has_thermal = 0;
    if (g_pdh.query) {
        if (PdhCollectQueryData(g_pdh.query) == ERROR_SUCCESS) {
            has_cpu_perf = pdh_read_double(g_pdh.c_cpu_perf, &pdh_cpu_perf);
            has_disk_time = pdh_read_double(g_pdh.c_disk_time, &pdh_disk_time);
            has_disk_r = pdh_read_double(g_pdh.c_disk_read, &pdh_disk_r);
            has_disk_w = pdh_read_double(g_pdh.c_disk_write, &pdh_disk_w);
            has_gpu_util = pdh_read_array_sum_or_max(g_pdh.c_gpu_util, 0, &pdh_gpu_util);
            has_thermal = pdh_read_array_sum_or_max(g_pdh.c_thermal, 1, &pdh_thermal_dk);
            if (has_disk_time && pdh_disk_time > 100.0) pdh_disk_time = 100.0;
            if (has_disk_time && pdh_disk_time < 0.0) pdh_disk_time = 0.0;
            if (has_gpu_util && pdh_gpu_util > 100.0) pdh_gpu_util = 100.0;
            if (has_gpu_util && pdh_gpu_util < 0.0) pdh_gpu_util = 0.0;
        }
    }

    if (!has_ring0_cpu_temp && has_thermal && pdh_thermal_dk > 2500.0 && pdh_thermal_dk < 4500.0) {
        double tc = (pdh_thermal_dk / 10.0) - 273.15;
        pos = append_sens_tracked(buf, cap, pos, 1, "Windows ACPI", "ACPI Thermal Zone", "C", tc);
    }

    double nvme_temp_c = 0.0;
    if (query_native_nvme_temp_c(&nvme_temp_c)) {
        pos = append_sens_tracked(buf, cap, pos, 1, "Windows Storage", "Drive Temperature", "C", nvme_temp_c);
    }

    if (g_nvml.available) {
        unsigned int uval = 0;
        if (g_nvml.get_temp && g_nvml.get_temp(g_nvml.dev, 0, &uval) == 0) {
            pos = append_sens_tracked(buf, cap, pos, 1, "NVIDIA NVML", "GPU Core Temperature", "C", (double)uval);
        }
        if (g_nvml.get_fan && g_nvml.get_fan(g_nvml.dev, &uval) == 0) {
            pos = append_sens_tracked(buf, cap, pos, 3, "NVIDIA NVML", "GPU Fan Speed", "%", (double)uval);
        }
        if (g_nvml.get_power && g_nvml.get_power(g_nvml.dev, &uval) == 0) {
            pos = append_sens_tracked(buf, cap, pos, 5, "NVIDIA NVML", "GPU Power", "W", (double)uval / 1000.0);
        }
        if (g_nvml.get_clock && g_nvml.get_clock(g_nvml.dev, 0, &uval) == 0) {
            pos = append_sens_tracked(buf, cap, pos, 6, "NVIDIA NVML", "GPU Clock", "MHz", (double)uval);
        }
        NvmlUtil nu = {0, 0};
        if (g_nvml.get_util && g_nvml.get_util(g_nvml.dev, &nu) == 0) {
            pos = append_sens_tracked(buf, cap, pos, 7, "NVIDIA NVML", "GPU Core Load", "%", (double)nu.gpu);
        }
    }

    if (has_cpu_perf && g_pdh.base_mhz > 0) {
        double eff_mhz = (double)g_pdh.base_mhz * (pdh_cpu_perf / 100.0);
        pos = append_sens_tracked(buf, cap, pos, 6, "Windows PDH", "CPU Effective Clock", "MHz", eff_mhz);
    }
    pos = append_sens_tracked(buf, cap, pos, 7, "Windows OS", "Total CPU Usage", "%", win_cpu);
    pos = append_sens_tracked(buf, cap, pos, 7, "Windows OS", "Physical Memory Load", "%", ram_load);
    if (has_gpu_util) {
        pos = append_sens_tracked(buf, cap, pos, 7, "Windows PDH", "GPU D3D Usage", "%", pdh_gpu_util);
    }
    if (has_disk_time) {
        pos = append_sens_tracked(buf, cap, pos, 7, "Windows PDH", "Total Activity", "%", pdh_disk_time);
    }
    if (has_disk_r) {
        pos = append_sens_tracked(buf, cap, pos, 8, "Windows PDH", "Read Rate", "MB/s", pdh_disk_r / (1024.0 * 1024.0));
    }
    if (has_disk_w) {
        pos = append_sens_tracked(buf, cap, pos, 8, "Windows PDH", "Write Rate", "MB/s", pdh_disk_w / (1024.0 * 1024.0));
    }
    if (bat_pct >= 0) {
        pos = append_sens_tracked(buf, cap, pos, 8, "Windows Power", "Charge Level", "%", (double)bat_pct);
    }
    return (uint64_t)pos;
}

/* =========================================================================
 * Stress Kernels (CPU, Memory, Disk, GPU D3D11 Compute, Combined)
 * ========================================================================= */

typedef struct {
    volatile LONG cancel;
    volatile LONG running;
    volatile LONG done;
    uint32_t kind;
    uint32_t duration_sec;
    uint32_t alloc_mb;
    char scratch_path[512];
    double start_time;
    double elapsed_sec;

    /* Live + final metrics */
    double cpu_mflops;
    double mem_alloc_gb;
    double mem_bw_gbs;
    int64_t mem_errors;
    int64_t mem_total_bytes;
    double disk_seq_write_mbs;
    double disk_seq_read_mbs;
    double disk_rand4k_iops;
    double disk_total_gb;
    int gpu_used_d3d11;
    int64_t gpu_dispatches;
    double gpu_dps;
    double gpu_gflops;
    char gpu_status[160];

    HANDLE thread;
    CRITICAL_SECTION lock;
    int lock_init;
} JobCtx;

static JobCtx g_job;

static void ensure_job_lock(void) {
    if (!g_job.lock_init) {
        InitializeCriticalSection(&g_job.lock);
        g_job.lock_init = 1;
    }
}

/* --- CPU Stress --- */
static volatile LONG g_cpu_load_pct = 100;

void hw_stress_set_cpu_load_pct(int32_t pct) {
    if (pct < 5) pct = 5;
    if (pct > 100) pct = 100;
    InterlockedExchange(&g_cpu_load_pct, (LONG)pct);
}

typedef struct {
    int idx;
    double end_time;
    volatile LONG *cancel;
    int64_t ops;
} CpuWorkerArg;

static DWORD WINAPI cpu_worker_proc(LPVOID p) {
    CpuWorkerArg *arg = (CpuWorkerArg *)p;
    double a = 1.000001 + (double)arg->idx * 0.01;
    double b = 0.999999 + (double)arg->idx * 0.02;
    double c = 1.41421356;
    double d = 2.71828182;
    int64_t local_ops = 0;

    /* Slight stagger per thread so partial-load PWM windows smooth total package power */
    LONG init_pct = InterlockedCompareExchange(&g_cpu_load_pct, 0, 0);
    if (init_pct < 100 && arg->idx > 0) {
        Sleep((DWORD)((arg->idx % 5) * 3));
    }

    while (!InterlockedCompareExchange(arg->cancel, 0, 0) && now_sec() < arg->end_time) {
        LONG pct = InterlockedCompareExchange(&g_cpu_load_pct, 0, 0);
        if (pct >= 100) {
            for (int i = 0; i < 4096; i++) {
                a = a * b + c;
                b = b * d - a * 0.000001;
                c = sqrt(fabs(a) + 1.0);
                d = sin(c) * cos(b) + 1.5;
                if (a > 1e10 || a < -1e10) a = 1.000001;
                if (b > 1e10 || b < -1e10) b = 0.999999;
            }
            local_ops += 4096LL * 8LL;
        } else {
            if (pct < 5) pct = 5;
            const double window_sec = 0.050; /* 50 ms PWM period */
            double busy_sec = window_sec * ((double)pct / 100.0);
            double slice_start = now_sec();
            double busy_end = slice_start + busy_sec;
            if (busy_end > arg->end_time) busy_end = arg->end_time;

            while (!InterlockedCompareExchange(arg->cancel, 0, 0) && now_sec() < busy_end) {
                for (int i = 0; i < 512; i++) {
                    a = a * b + c;
                    b = b * d - a * 0.000001;
                    c = sqrt(fabs(a) + 1.0);
                    d = sin(c) * cos(b) + 1.5;
                    if (a > 1e10 || a < -1e10) a = 1.000001;
                    if (b > 1e10 || b < -1e10) b = 0.999999;
                }
                local_ops += 512LL * 8LL;
            }

            double now_t = now_sec();
            double slice_end = slice_start + window_sec;
            if (slice_end > arg->end_time) slice_end = arg->end_time;
            double rem_sec = slice_end - now_t;
            if (rem_sec > 0.001 && !InterlockedCompareExchange(arg->cancel, 0, 0)) {
                DWORD ms = (DWORD)(rem_sec * 1000.0);
                if (ms > 0) Sleep(ms);
            }
        }
    }
    if (a == 123456.789 && d == 987654.321) {
        InterlockedExchange(arg->cancel, 1);
    }
    arg->ops = local_ops;
    return 0;
}

static double run_cpu_kernel(uint32_t duration_sec, volatile LONG *cancel) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int threads = (int)si.dwNumberOfProcessors;
    if (threads < 1) threads = 1;
    if (threads > 64) threads = 64;

    timeBeginPeriod(1);
    CpuWorkerArg args[64];
    HANDLE hs[64];
    double t0 = now_sec();
    double end_t = t0 + (double)duration_sec;

    int created = 0;
    for (int i = 0; i < threads; i++) {
        args[i].idx = i;
        args[i].end_time = end_t;
        args[i].cancel = cancel;
        args[i].ops = 0;
        hs[i] = CreateThread(NULL, 0, cpu_worker_proc, &args[i], 0, NULL);
        if (hs[i]) created++;
    }
    if (created > 0) {
        WaitForMultipleObjects((DWORD)created, hs, TRUE, INFINITE);
        for (int i = 0; i < created; i++) CloseHandle(hs[i]);
    }
    timeEndPeriod(1);
    double dt = now_sec() - t0;
    if (dt < 0.001) dt = 0.001;
    int64_t total = 0;
    for (int i = 0; i < created; i++) total += args[i].ops;
    double mflops = ((double)total / 1e6) / dt;
    EnterCriticalSection(&g_job.lock);
    g_job.cpu_mflops = mflops;
    LeaveCriticalSection(&g_job.lock);
    return mflops;
}

/* --- Memory Stress --- */
typedef struct {
    int idx;
    double *buf;
    size_t elems;
    double end_time;
    volatile LONG *cancel;
    int64_t bytes_done;
    int64_t errors;
} MemWorkerArg;

static DWORD WINAPI mem_worker_proc(LPVOID p) {
    MemWorkerArg *arg = (MemWorkerArg *)p;
    double *buf = arg->buf;
    size_t n = arg->elems;
    int64_t local_bytes = 0;
    int64_t local_err = 0;
    double pass = 1.0;

    while (!InterlockedCompareExchange(arg->cancel, 0, 0) && now_sec() < arg->end_time) {
        double val = pass + (double)arg->idx * 0.125;
        for (size_t i = 0; i < n; i++) {
            buf[i] = val + (double)(i & 255);
        }
        local_bytes += (int64_t)n * 8LL;
        if (InterlockedCompareExchange(arg->cancel, 0, 0) || now_sec() >= arg->end_time) break;
        for (size_t i = 0; i < n; i++) {
            double expected = val + (double)(i & 255);
            if (buf[i] != expected) local_err++;
        }
        local_bytes += (int64_t)n * 8LL;
        pass += 1.0;
    }
    arg->bytes_done = local_bytes;
    arg->errors = local_err;
    return 0;
}

static void run_mem_kernel(uint32_t duration_sec, uint32_t alloc_mb, volatile LONG *cancel) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int threads = (int)si.dwNumberOfProcessors;
    if (threads < 1) threads = 1;
    if (threads > 8) threads = 8;

    uint32_t chunk_mb = alloc_mb / (uint32_t)threads;
    if (chunk_mb < 64) chunk_mb = 64;
    size_t chunk_bytes = (size_t)chunk_mb * 1024ULL * 1024ULL;
    size_t elems = chunk_bytes / sizeof(double);

    MemWorkerArg args[8];
    HANDLE hs[8];
    memset(args, 0, sizeof(args));
    memset(hs, 0, sizeof(hs));

    int alloc_ok = 0;
    for (int i = 0; i < threads; i++) {
        args[i].buf = (double *)VirtualAlloc(NULL, chunk_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!args[i].buf) break;
        for (size_t j = 0; j < elems; j += 512) args[i].buf[j] = (double)(j + (size_t)i);
        args[i].idx = i;
        args[i].elems = elems;
        args[i].cancel = cancel;
        alloc_ok++;
    }

    double t0 = now_sec();
    double end_t = t0 + (double)duration_sec;
    int created = 0;
    for (int i = 0; i < alloc_ok; i++) {
        args[i].end_time = end_t;
        hs[i] = CreateThread(NULL, 0, mem_worker_proc, &args[i], 0, NULL);
        if (hs[i]) created++;
    }
    if (created > 0) {
        WaitForMultipleObjects((DWORD)created, hs, TRUE, INFINITE);
        for (int i = 0; i < created; i++) CloseHandle(hs[i]);
    }
    double dt = now_sec() - t0;
    if (dt < 0.001) dt = 0.001;

    int64_t total_bytes = 0;
    int64_t total_err = 0;
    for (int i = 0; i < alloc_ok; i++) {
        total_bytes += args[i].bytes_done;
        total_err += args[i].errors;
        if (args[i].buf) VirtualFree(args[i].buf, 0, MEM_RELEASE);
    }

    double alloc_gb = ((double)chunk_mb * (double)alloc_ok) / 1024.0;
    double bw_gbs = ((double)total_bytes / (1024.0 * 1024.0 * 1024.0)) / dt;
    EnterCriticalSection(&g_job.lock);
    g_job.mem_alloc_gb = alloc_gb;
    g_job.mem_bw_gbs = bw_gbs;
    g_job.mem_errors = total_err;
    g_job.mem_total_bytes = total_bytes;
    LeaveCriticalSection(&g_job.lock);
}

/* --- Disk Stress --- */
static uint64_t xorshift64(uint64_t *state) {
    uint64_t x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return x;
}

static void run_disk_kernel(const char *path, uint32_t duration_sec, volatile LONG *cancel) {
    const DWORD block_size = 1024 * 1024; /* 1 MB */
    const int64_t target_size = 512LL * 1024LL * 1024LL; /* 512 MB */
    uint8_t *buf = (uint8_t *)malloc(block_size);
    if (!buf) return;
    uint64_t rng = 0x2A2A2A2A55AA55AAULL;
    for (DWORD i = 0; i < block_size; i += 8) {
        uint64_t v = xorshift64(&rng);
        memcpy(buf + i, &v, 8);
    }

    uint32_t seq_w_sec = duration_sec / 3;
    if (seq_w_sec < 2) seq_w_sec = 2;
    uint32_t seq_r_sec = duration_sec / 3;
    if (seq_r_sec < 2) seq_r_sec = 2;
    uint32_t rand_sec = (duration_sec > seq_w_sec + seq_r_sec) ? (duration_sec - seq_w_sec - seq_r_sec) : 2;

    int64_t total_bytes = 0;
    double seq_w_mbs = 0.0, seq_r_mbs = 0.0, rand_iops = 0.0;

    /* Phase 1: Sequential Write (WriteThrough) */
    HANDLE hf = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
    int64_t actual_size = 0;
    if (hf != INVALID_HANDLE_VALUE) {
        double t0 = now_sec();
        int64_t wbytes = 0;
        int64_t pos = 0;
        while ((now_sec() - t0) < (double)seq_w_sec && !InterlockedCompareExchange(cancel, 0, 0)) {
            if (pos >= target_size) {
                LARGE_INTEGER zero = {0};
                SetFilePointerEx(hf, zero, NULL, FILE_BEGIN);
                pos = 0;
            }
            DWORD written = 0;
            if (!WriteFile(hf, buf, block_size, &written, NULL) || written == 0) break;
            wbytes += written;
            pos += written;
            if (pos > actual_size) actual_size = pos;
        }
        FlushFileBuffers(hf);
        double dt = now_sec() - t0;
        if (dt < 0.001) dt = 0.001;
        seq_w_mbs = ((double)wbytes / (1024.0 * 1024.0)) / dt;
        total_bytes += wbytes;
        CloseHandle(hf);
    }

    /* Phase 2: Sequential Read */
    if (actual_size > 0 && !InterlockedCompareExchange(cancel, 0, 0)) {
        hf = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        if (hf != INVALID_HANDLE_VALUE) {
            double t0 = now_sec();
            int64_t rbytes = 0;
            while ((now_sec() - t0) < (double)seq_r_sec && !InterlockedCompareExchange(cancel, 0, 0)) {
                DWORD got = 0;
                if (!ReadFile(hf, buf, block_size, &got, NULL) || got == 0) {
                    LARGE_INTEGER zero = {0};
                    SetFilePointerEx(hf, zero, NULL, FILE_BEGIN);
                    continue;
                }
                rbytes += got;
            }
            double dt = now_sec() - t0;
            if (dt < 0.001) dt = 0.001;
            seq_r_mbs = ((double)rbytes / (1024.0 * 1024.0)) / dt;
            total_bytes += rbytes;
            CloseHandle(hf);
        }
    }

    /* Phase 3: Random 4K Mixed (70% Read, 30% Write) */
    if (actual_size >= 4096 && !InterlockedCompareExchange(cancel, 0, 0)) {
        uint8_t buf4k[4096];
        for (int i = 0; i < 4096; i++) buf4k[i] = (uint8_t)((i * 37) ^ 0xA5);
        int64_t max_blk = (actual_size / 4096LL) - 1;
        if (max_blk < 1) max_blk = 1;
        hf = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS | FILE_FLAG_WRITE_THROUGH, NULL);
        if (hf != INVALID_HANDLE_VALUE) {
            double t0 = now_sec();
            int64_t iops = 0;
            uint64_t rng2 = 0x9988776655443322ULL;
            while ((now_sec() - t0) < (double)rand_sec && !InterlockedCompareExchange(cancel, 0, 0)) {
                int64_t blk = (int64_t)(xorshift64(&rng2) % (uint64_t)max_blk);
                LARGE_INTEGER li;
                li.QuadPart = blk * 4096LL;
                SetFilePointerEx(hf, li, NULL, FILE_BEGIN);
                DWORD xfer = 0;
                if ((iops % 10) < 3) {
                    WriteFile(hf, buf4k, 4096, &xfer, NULL);
                } else {
                    ReadFile(hf, buf4k, 4096, &xfer, NULL);
                }
                iops++;
            }
            double dt = now_sec() - t0;
            if (dt < 0.001) dt = 0.001;
            rand_iops = (double)iops / dt;
            total_bytes += iops * 4096LL;
            CloseHandle(hf);
        }
    }

    DeleteFileA(path);
    free(buf);

    EnterCriticalSection(&g_job.lock);
    g_job.disk_seq_write_mbs = seq_w_mbs;
    g_job.disk_seq_read_mbs = seq_r_mbs;
    g_job.disk_rand4k_iops = rand_iops;
    g_job.disk_total_gb = (double)total_bytes / (1024.0 * 1024.0 * 1024.0);
    LeaveCriticalSection(&g_job.lock);
}

/* --- GPU Stress (Direct3D 11 Compute Shader) --- */
static void run_gpu_kernel(uint32_t duration_sec, volatile LONG *cancel) {
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *ctx = NULL;
    ID3DBlob *blob = NULL;
    ID3DBlob *err_blob = NULL;
    ID3D11Buffer *buffer = NULL;
    ID3D11UnorderedAccessView *uav = NULL;
    ID3D11ComputeShader *shader = NULL;
    ID3D11Query *query = NULL;

    int used_d3d11 = 0;
    int64_t dispatches = 0;
    double dps = 0.0;
    double gflops = 0.0;
    char status[160] = "Not initialized";

    D3D_FEATURE_LEVEL levels[2] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL achieved = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, levels, 2,
                                   D3D11_SDK_VERSION, &device, &achieved, &ctx);
    if (FAILED(hr) || !device || !ctx) {
        snprintf(status, sizeof(status), "D3D11CreateDevice failed: 0x%08lX", (unsigned long)hr);
        goto cleanup;
    }

    const char *hlsl =
        "RWStructuredBuffer<float4> OutBuf : register(u0);\n"
        "[numthreads(64, 1, 1)]\n"
        "void CSMain(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    uint idx = id.x & 65535;\n"
        "    float4 a = float4(1.0001f + (id.x * 0.00001f), 0.9999f, 1.4142f, 2.7182f);\n"
        "    float4 b = float4(0.9997f, 1.0003f, 0.7071f, 0.3678f);\n"
        "    float4 c = float4(0.1234f, 0.5678f, 0.9101f, 0.3141f);\n"
        "    [loop]\n"
        "    for (uint i = 0; i < 512; i++)\n"
        "    {\n"
        "        a = mad(a, b, c);\n"
        "        b = mad(b, c, -a * 0.0001f);\n"
        "        a = sin(a) * cos(b) + c;\n"
        "        b = rsqrt(abs(a) + 1.0f) + 0.5f;\n"
        "    }\n"
        "    OutBuf[idx] = a + b;\n"
        "}\n";

    hr = D3DCompile(hlsl, strlen(hlsl), "GpuStress.hlsl", NULL, NULL, "CSMain", "cs_5_0", 0, 0, &blob, &err_blob);
    if (FAILED(hr) || !blob) {
        snprintf(status, sizeof(status), "D3DCompile failed: 0x%08lX", (unsigned long)hr);
        goto cleanup;
    }

    hr = ID3D11Device_CreateComputeShader(device, ID3D10Blob_GetBufferPointer(blob),
                                          ID3D10Blob_GetBufferSize(blob), NULL, &shader);
    if (FAILED(hr) || !shader) {
        snprintf(status, sizeof(status), "CreateComputeShader failed: 0x%08lX", (unsigned long)hr);
        goto cleanup;
    }

    D3D11_BUFFER_DESC bdesc;
    ZeroMemory(&bdesc, sizeof(bdesc));
    bdesc.ByteWidth = 65536 * 16;
    bdesc.Usage = D3D11_USAGE_DEFAULT;
    bdesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    bdesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    bdesc.StructureByteStride = 16;
    hr = ID3D11Device_CreateBuffer(device, &bdesc, NULL, &buffer);
    if (FAILED(hr) || !buffer) {
        snprintf(status, sizeof(status), "CreateBuffer failed: 0x%08lX", (unsigned long)hr);
        goto cleanup;
    }

    D3D11_UNORDERED_ACCESS_VIEW_DESC udesc;
    ZeroMemory(&udesc, sizeof(udesc));
    udesc.Format = DXGI_FORMAT_UNKNOWN;
    udesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    udesc.Buffer.FirstElement = 0;
    udesc.Buffer.NumElements = 65536;
    hr = ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)buffer, &udesc, &uav);
    if (FAILED(hr) || !uav) {
        snprintf(status, sizeof(status), "CreateUAV failed: 0x%08lX", (unsigned long)hr);
        goto cleanup;
    }

    D3D11_QUERY_DESC qdesc;
    ZeroMemory(&qdesc, sizeof(qdesc));
    qdesc.Query = D3D11_QUERY_EVENT;
    hr = ID3D11Device_CreateQuery(device, &qdesc, &query);
    if (FAILED(hr) || !query) {
        snprintf(status, sizeof(status), "CreateQuery failed: 0x%08lX", (unsigned long)hr);
        goto cleanup;
    }

    ID3D11DeviceContext_CSSetShader(ctx, shader, NULL, 0);
    UINT init_cnt = 0xFFFFFFFFu;
    ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &uav, &init_cnt);

    const UINT groups = 1024;
    double t0 = now_sec();
    while ((now_sec() - t0) < (double)duration_sec && !InterlockedCompareExchange(cancel, 0, 0)) {
        for (int b = 0; b < 4; b++) {
            ID3D11DeviceContext_Dispatch(ctx, groups, 1, 1);
            dispatches++;
        }
        ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)query);
        ID3D11DeviceContext_Flush(ctx);
        UINT done_flag = 0;
        while (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)query, &done_flag, sizeof(done_flag), 0) == S_FALSE) {
            if ((now_sec() - t0) >= (double)duration_sec + 2.0 || InterlockedCompareExchange(cancel, 0, 0)) break;
            SwitchToThread();
        }
    }
    double dt = now_sec() - t0;
    if (dt < 0.001) dt = 0.001;

    used_d3d11 = 1;
    dps = (double)dispatches / dt;
    double flops_per_dispatch = (double)groups * 64.0 * 512.0 * 40.0;
    gflops = ((double)dispatches * flops_per_dispatch / 1e9) / dt;
    snprintf(status, sizeof(status), "OK (D3D11 Feature Level 0x%X)", (unsigned)achieved);

cleanup:
    if (query) ID3D11Query_Release(query);
    if (uav) ID3D11UnorderedAccessView_Release(uav);
    if (buffer) ID3D11Buffer_Release(buffer);
    if (shader) ID3D11ComputeShader_Release(shader);
    if (err_blob) ID3D10Blob_Release(err_blob);
    if (blob) ID3D10Blob_Release(blob);
    if (ctx) ID3D11DeviceContext_Release(ctx);
    if (device) ID3D11Device_Release(device);

    EnterCriticalSection(&g_job.lock);
    g_job.gpu_used_d3d11 = used_d3d11;
    g_job.gpu_dispatches = dispatches;
    g_job.gpu_dps = dps;
    g_job.gpu_gflops = gflops;
    snprintf(g_job.gpu_status, sizeof(g_job.gpu_status), "%s", status);
    LeaveCriticalSection(&g_job.lock);
}

/* --- Combined Stress Helpers --- */
typedef struct {
    uint32_t duration_sec;
    uint32_t alloc_mb;
    char scratch_path[512];
    volatile LONG *cancel;
} SubTaskArg;

static DWORD WINAPI sub_cpu_proc(LPVOID p) {
    SubTaskArg *a = (SubTaskArg *)p;
    run_cpu_kernel(a->duration_sec, a->cancel);
    return 0;
}
static DWORD WINAPI sub_mem_proc(LPVOID p) {
    SubTaskArg *a = (SubTaskArg *)p;
    run_mem_kernel(a->duration_sec, a->alloc_mb, a->cancel);
    return 0;
}
static DWORD WINAPI sub_disk_proc(LPVOID p) {
    SubTaskArg *a = (SubTaskArg *)p;
    run_disk_kernel(a->scratch_path, a->duration_sec, a->cancel);
    return 0;
}
static DWORD WINAPI sub_gpu_proc(LPVOID p) {
    SubTaskArg *a = (SubTaskArg *)p;
    run_gpu_kernel(a->duration_sec, a->cancel);
    return 0;
}

static DWORD WINAPI job_main_proc(LPVOID p) {
    (void)p;
    uint32_t kind = g_job.kind;
    uint32_t dur = g_job.duration_sec;
    uint32_t alloc_mb = g_job.alloc_mb;

    if (kind == 1) {
        run_cpu_kernel(dur, &g_job.cancel);
    } else if (kind == 2) {
        run_mem_kernel(dur, alloc_mb, &g_job.cancel);
    } else if (kind == 3) {
        run_disk_kernel(g_job.scratch_path, dur, &g_job.cancel);
    } else if (kind == 4) {
        run_gpu_kernel(dur, &g_job.cancel);
    } else if (kind == 5) {
        SubTaskArg a;
        a.duration_sec = dur;
        a.alloc_mb = alloc_mb;
        snprintf(a.scratch_path, sizeof(a.scratch_path), "%s", g_job.scratch_path);
        a.cancel = &g_job.cancel;
        HANDLE hs[4];
        hs[0] = CreateThread(NULL, 0, sub_cpu_proc, &a, 0, NULL);
        hs[1] = CreateThread(NULL, 0, sub_mem_proc, &a, 0, NULL);
        hs[2] = CreateThread(NULL, 0, sub_disk_proc, &a, 0, NULL);
        hs[3] = CreateThread(NULL, 0, sub_gpu_proc, &a, 0, NULL);
        for (int i = 0; i < 4; i++) {
            if (hs[i]) {
                WaitForSingleObject(hs[i], INFINITE);
                CloseHandle(hs[i]);
            }
        }
    }

    EnterCriticalSection(&g_job.lock);
    g_job.elapsed_sec = now_sec() - g_job.start_time;
    LeaveCriticalSection(&g_job.lock);

    InterlockedExchange(&g_job.running, 0);
    InterlockedExchange(&g_job.done, 1);
    return 0;
}

int32_t hw_stress_job_start(uint32_t kind, uint32_t duration_sec, uint32_t alloc_mb,
                            const uint8_t *scratch_ptr, size_t scratch_len) {
    ensure_job_lock();
    if (InterlockedCompareExchange(&g_job.running, 0, 0) != 0) {
        return -1;
    }
    if (g_job.thread) {
        WaitForSingleObject(g_job.thread, INFINITE);
        CloseHandle(g_job.thread);
        g_job.thread = NULL;
    }

    EnterCriticalSection(&g_job.lock);
    g_job.kind = kind;
    g_job.duration_sec = duration_sec > 0 ? duration_sec : 1;
    g_job.alloc_mb = alloc_mb > 0 ? alloc_mb : 1024;
    size_t slen = scratch_len < sizeof(g_job.scratch_path) - 1 ? scratch_len : sizeof(g_job.scratch_path) - 1;
    if (scratch_ptr && slen > 0) memcpy(g_job.scratch_path, scratch_ptr, slen);
    g_job.scratch_path[slen] = '\0';
    g_job.start_time = now_sec();
    g_job.elapsed_sec = 0.0;
    g_job.cpu_mflops = 0.0;
    g_job.mem_alloc_gb = 0.0;
    g_job.mem_bw_gbs = 0.0;
    g_job.mem_errors = 0;
    g_job.mem_total_bytes = 0;
    g_job.disk_seq_write_mbs = 0.0;
    g_job.disk_seq_read_mbs = 0.0;
    g_job.disk_rand4k_iops = 0.0;
    g_job.disk_total_gb = 0.0;
    g_job.gpu_used_d3d11 = 0;
    g_job.gpu_dispatches = 0;
    g_job.gpu_dps = 0.0;
    g_job.gpu_gflops = 0.0;
    g_job.gpu_status[0] = '\0';
    LeaveCriticalSection(&g_job.lock);

    InterlockedExchange(&g_job.cancel, 0);
    InterlockedExchange(&g_job.done, 0);
    InterlockedExchange(&g_job.running, 1);

    g_job.thread = CreateThread(NULL, 0, job_main_proc, NULL, 0, NULL);
    if (!g_job.thread) {
        InterlockedExchange(&g_job.running, 0);
        return -2;
    }
    return 0;
}

uint64_t hw_stress_job_poll(uint8_t *buf, size_t cap) {
    ensure_job_lock();
    LONG running = InterlockedCompareExchange(&g_job.running, 0, 0);
    LONG done = InterlockedCompareExchange(&g_job.done, 0, 0);

    EnterCriticalSection(&g_job.lock);
    double elapsed = running ? (now_sec() - g_job.start_time) : g_job.elapsed_sec;
    char tmp[1024];
    snprintf(tmp, sizeof(tmp),
        "running=%ld\n"
        "done=%ld\n"
        "kind=%u\n"
        "elapsed=%.2f\n"
        "duration=%u\n"
        "cpu_mflops=%.1f\n"
        "mem_alloc_gb=%.2f\n"
        "mem_bw_gbs=%.2f\n"
        "mem_errors=%lld\n"
        "mem_total_bytes=%lld\n"
        "disk_seq_w=%.1f\n"
        "disk_seq_r=%.1f\n"
        "disk_iops=%.0f\n"
        "disk_total_gb=%.2f\n"
        "gpu_ok=%d\n"
        "gpu_dispatches=%lld\n"
        "gpu_dps=%.1f\n"
        "gpu_gflops=%.1f\n"
        "gpu_status=%s\n",
        running, done, g_job.kind, elapsed, g_job.duration_sec,
        g_job.cpu_mflops,
        g_job.mem_alloc_gb, g_job.mem_bw_gbs,
        (long long)g_job.mem_errors, (long long)g_job.mem_total_bytes,
        g_job.disk_seq_write_mbs, g_job.disk_seq_read_mbs,
        g_job.disk_rand4k_iops, g_job.disk_total_gb,
        g_job.gpu_used_d3d11, (long long)g_job.gpu_dispatches,
        g_job.gpu_dps, g_job.gpu_gflops, g_job.gpu_status);
    LeaveCriticalSection(&g_job.lock);

    return (uint64_t)append_str(buf, cap, 0, tmp);
}

void hw_stress_job_cancel(void) {
    ensure_job_lock();
    InterlockedExchange(&g_job.cancel, 1);
}

void hw_stress_job_wait_stop(void) {
    ensure_job_lock();
    InterlockedExchange(&g_job.cancel, 1);
    if (g_job.thread) {
        WaitForSingleObject(g_job.thread, 10000);
        CloseHandle(g_job.thread);
        g_job.thread = NULL;
    }
}

/* =========================================================================
 * Local Time & Shell Open
 * ========================================================================= */

uint64_t hw_stress_local_time(uint32_t fmt, uint8_t *buf, size_t cap) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char tmp[64];
    if (fmt == 1) {
        snprintf(tmp, sizeof(tmp), "%04u-%02u-%02u_%02u-%02u-%02u",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    } else if (fmt == 2) {
        snprintf(tmp, sizeof(tmp), "%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
    } else {
        snprintf(tmp, sizeof(tmp), "%04u-%02u-%02u %02u:%02u:%02u",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    }
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

int32_t hw_stress_open_path(const uint8_t *path_ptr, size_t path_len) {
    if (!path_ptr || path_len == 0) return -1;
    char utf8[1024];
    size_t n = path_len < sizeof(utf8) - 1 ? path_len : sizeof(utf8) - 1;
    memcpy(utf8, path_ptr, n);
    utf8[n] = '\0';
    WCHAR wide[1024];
    int wn = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide, 1024);
    if (wn <= 0) return -2;
    HINSTANCE res = ShellExecuteW(NULL, L"open", wide, NULL, NULL, SW_SHOWNORMAL);
    return ((intptr_t)res > 32) ? 0 : -3;
}

/* =========================================================================
 * Display & Refresh Rate Diagnostics (EnumDisplaySettings + DWM VSync Probe)
 * ========================================================================= */

uint64_t hw_stress_get_display_info(uint8_t *buf, size_t cap) {
    DEVMODEW dm;
    ZeroMemory(&dm, sizeof(dm));
    dm.dmSize = sizeof(dm);
    uint32_t width = 0, height = 0, hz = 60, bpp = 32;
    if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &dm)) {
        width = (uint32_t)dm.dmPelsWidth;
        height = (uint32_t)dm.dmPelsHeight;
        hz = (uint32_t)dm.dmDisplayFrequency;
        bpp = (uint32_t)dm.dmBitsPerPel;
    }

    double dwm_hz = (double)hz;
    double dwm_frame_ms = (hz > 0) ? (1000.0 / (double)hz) : 16.667;
    DWM_TIMING_INFO dti;
    ZeroMemory(&dti, sizeof(dti));
    dti.cbSize = sizeof(dti);
    if (SUCCEEDED(DwmGetCompositionTimingInfo(NULL, &dti))) {
        if (dti.rateRefresh.uiDenominator > 0 && dti.rateRefresh.uiNumerator > 0) {
            dwm_hz = (double)dti.rateRefresh.uiNumerator / (double)dti.rateRefresh.uiDenominator;
        }
        LARGE_INTEGER freq;
        QueryPerformanceFrequency(&freq);
        if (dti.qpcRefreshPeriod > 0 && freq.QuadPart > 0) {
            dwm_frame_ms = ((double)dti.qpcRefreshPeriod * 1000.0) / (double)freq.QuadPart;
        }
    }

    DISPLAY_DEVICEW dd;
    ZeroMemory(&dd, sizeof(dd));
    dd.cb = sizeof(dd);
    char mon_name[128] = "Primary Display";
    if (EnumDisplayDevicesW(NULL, 0, &dd, 0)) {
        DISPLAY_DEVICEW mon;
        ZeroMemory(&mon, sizeof(mon));
        mon.cb = sizeof(mon);
        if (EnumDisplayDevicesW(dd.DeviceName, 0, &mon, 0) && mon.DeviceString[0]) {
            WideCharToMultiByte(CP_UTF8, 0, mon.DeviceString, -1, mon_name, sizeof(mon_name), NULL, NULL);
            sanitize_field(mon_name);
            trim_spaces(mon_name);
        }
    }

    char tmp[512];
    snprintf(tmp, sizeof(tmp),
        "monitor=%s\n"
        "width=%u\n"
        "height=%u\n"
        "hz=%u\n"
        "bpp=%u\n"
        "dwm_hz=%.3f\n"
        "dwm_frame_ms=%.3f\n",
        mon_name, width, height, hz, bpp, dwm_hz, dwm_frame_ms);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

typedef struct {
    volatile LONG running;
    volatile LONG stop;
    CRITICAL_SECTION lock;
    int lock_init;
    HANDLE thread;
    double measured_hz;
    double avg_frame_ms;
    double min_frame_ms;
    double max_frame_ms;
    double jitter_ms;
    uint64_t frames;
    uint64_t dropped;
    double recent_ms[120];
    uint32_t recent_n;
} RefreshProbeCtx;

static RefreshProbeCtx g_rf = {0};

static void ensure_rf_lock(void) {
    if (!g_rf.lock_init) {
        InitializeCriticalSection(&g_rf.lock);
        g_rf.lock_init = 1;
    }
}

static DWORD WINAPI refresh_probe_proc(LPVOID p) {
    (void)p;
    DwmFlush();
    double prev = now_sec();
    double sum_ms = 0.0;
    double min_ms = 1e9, max_ms = 0.0;
    uint64_t frames = 0, dropped = 0;

    while (!InterlockedCompareExchange(&g_rf.stop, 0, 0)) {
        if (FAILED(DwmFlush())) {
            Sleep(16);
        }
        double cur = now_sec();
        double dt_ms = (cur - prev) * 1000.0;
        prev = cur;
        if (dt_ms <= 0.1 || dt_ms > 500.0) continue;

        frames++;
        sum_ms += dt_ms;
        if (dt_ms < min_ms) min_ms = dt_ms;
        if (dt_ms > max_ms) max_ms = dt_ms;
        double avg = sum_ms / (double)frames;
        if (frames > 5 && dt_ms > avg * 1.45) dropped++;

        EnterCriticalSection(&g_rf.lock);
        g_rf.frames = frames;
        g_rf.dropped = dropped;
        g_rf.avg_frame_ms = avg;
        g_rf.min_frame_ms = min_ms;
        g_rf.max_frame_ms = max_ms;
        g_rf.measured_hz = (avg > 0.001) ? (1000.0 / avg) : 0.0;
        g_rf.jitter_ms = max_ms - min_ms;
        if (g_rf.recent_n < 120) {
            g_rf.recent_ms[g_rf.recent_n++] = dt_ms;
        } else {
            memmove(g_rf.recent_ms, g_rf.recent_ms + 1, 119 * sizeof(double));
            g_rf.recent_ms[119] = dt_ms;
        }
        LeaveCriticalSection(&g_rf.lock);
    }
    InterlockedExchange(&g_rf.running, 0);
    return 0;
}

int32_t hw_stress_refresh_start(void) {
    ensure_rf_lock();
    if (InterlockedCompareExchange(&g_rf.running, 0, 0) != 0) return 0;
    if (g_rf.thread) {
        WaitForSingleObject(g_rf.thread, 1000);
        CloseHandle(g_rf.thread);
        g_rf.thread = NULL;
    }
    EnterCriticalSection(&g_rf.lock);
    g_rf.measured_hz = 0.0;
    g_rf.avg_frame_ms = 0.0;
    g_rf.min_frame_ms = 0.0;
    g_rf.max_frame_ms = 0.0;
    g_rf.jitter_ms = 0.0;
    g_rf.frames = 0;
    g_rf.dropped = 0;
    g_rf.recent_n = 0;
    LeaveCriticalSection(&g_rf.lock);
    InterlockedExchange(&g_rf.stop, 0);
    InterlockedExchange(&g_rf.running, 1);
    g_rf.thread = CreateThread(NULL, 0, refresh_probe_proc, NULL, 0, NULL);
    return g_rf.thread ? 0 : -1;
}

void hw_stress_refresh_stop(void) {
    ensure_rf_lock();
    InterlockedExchange(&g_rf.stop, 1);
    if (g_rf.thread) {
        WaitForSingleObject(g_rf.thread, 1500);
        CloseHandle(g_rf.thread);
        g_rf.thread = NULL;
    }
    InterlockedExchange(&g_rf.running, 0);
}

uint64_t hw_stress_refresh_poll(uint8_t *buf, size_t cap) {
    ensure_rf_lock();
    LONG run = InterlockedCompareExchange(&g_rf.running, 0, 0);
    EnterCriticalSection(&g_rf.lock);
    char tmp[2048];
    int n = snprintf(tmp, sizeof(tmp),
        "running=%ld\n"
        "measured_hz=%.2f\n"
        "avg_ms=%.2f\n"
        "min_ms=%.2f\n"
        "max_ms=%.2f\n"
        "jitter_ms=%.2f\n"
        "frames=%llu\n"
        "dropped=%llu\n"
        "recent=",
        run, g_rf.measured_hz, g_rf.avg_frame_ms, g_rf.min_frame_ms,
        g_rf.max_frame_ms, g_rf.jitter_ms,
        (unsigned long long)g_rf.frames, (unsigned long long)g_rf.dropped);
    size_t pos = (n > 0) ? (size_t)n : 0;
    for (uint32_t i = 0; i < g_rf.recent_n && pos + 16 < sizeof(tmp); i++) {
        int m = snprintf(tmp + pos, sizeof(tmp) - pos, (i > 0) ? ",%.2f" : "%.2f", g_rf.recent_ms[i]);
        if (m > 0) pos += (size_t)m;
    }
    if (pos + 2 < sizeof(tmp)) {
        tmp[pos++] = '\n';
        tmp[pos] = '\0';
    }
    LeaveCriticalSection(&g_rf.lock);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

/* =========================================================================
 * Camera Test (Windows Media Foundation IMFSourceReader + Live Win32 Preview)
 * ========================================================================= */

typedef struct {
    volatile LONG running;
    volatile LONG stop;
    volatile LONG mirror;
    CRITICAL_SECTION lock;
    int lock_init;
    HANDLE thread;
    HWND preview_hwnd;
    char device_name[160];
    char status[160];
    uint32_t width;
    uint32_t height;
    double fps;
    uint64_t frames;
    double avg_luma;
    int device_count;
} CameraCtx;

static CameraCtx g_cam = {0};

static void ensure_cam_lock(void) {
    if (!g_cam.lock_init) {
        InitializeCriticalSection(&g_cam.lock);
        g_cam.lock_init = 1;
    }
}

static LRESULT CALLBACK cam_preview_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE) {
        InterlockedExchange(&g_cam.stop, 1);
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        InterlockedExchange(&g_cam.stop, 1);
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI camera_worker_proc(LPVOID p) {
    (void)p;
    HRESULT hr_co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    HRESULT hr_mf = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hr_mf)) {
        EnterCriticalSection(&g_cam.lock);
        snprintf(g_cam.status, sizeof(g_cam.status), "MFStartup failed: 0x%08lX", (unsigned long)hr_mf);
        LeaveCriticalSection(&g_cam.lock);
        if (SUCCEEDED(hr_co)) CoUninitialize();
        InterlockedExchange(&g_cam.running, 0);
        return 0;
    }

    IMFAttributes *attr = NULL;
    IMFActivate **devices = NULL;
    UINT32 count = 0;
    IMFMediaSource *source = NULL;
    IMFSourceReader *reader = NULL;
    IMFAttributes *rattr = NULL;
    IMFMediaType *req_type = NULL;
    IMFMediaType *cur_type = NULL;
    HWND hwnd = NULL;
    uint8_t *dib_buf = NULL;
    size_t dib_cap = 0;

    HRESULT hr = MFCreateAttributes(&attr, 1);
    if (FAILED(hr)) goto done;
    hr = IMFAttributes_SetGUID(attr, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    if (FAILED(hr)) goto done;
    hr = MFEnumDeviceSources(attr, &devices, &count);
    if (FAILED(hr) || count == 0 || !devices) {
        EnterCriticalSection(&g_cam.lock);
        g_cam.device_count = 0;
        snprintf(g_cam.status, sizeof(g_cam.status), "No webcam detected");
        LeaveCriticalSection(&g_cam.lock);
        goto done;
    }

    char dname[160] = "Webcam";
    WCHAR *wname = NULL;
    UINT32 wlen = 0;
    if (SUCCEEDED(IMFActivate_GetAllocatedString(devices[0], &MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &wname, &wlen)) && wname) {
        WideCharToMultiByte(CP_UTF8, 0, wname, -1, dname, sizeof(dname), NULL, NULL);
        sanitize_field(dname);
        trim_spaces(dname);
        CoTaskMemFree(wname);
    }
    EnterCriticalSection(&g_cam.lock);
    g_cam.device_count = (int)count;
    snprintf(g_cam.device_name, sizeof(g_cam.device_name), "%s", dname);
    snprintf(g_cam.status, sizeof(g_cam.status), "Opening %s...", dname);
    LeaveCriticalSection(&g_cam.lock);

    hr = IMFActivate_ActivateObject(devices[0], &IID_IMFMediaSource, (void **)&source);
    if (FAILED(hr) || !source) {
        EnterCriticalSection(&g_cam.lock);
        snprintf(g_cam.status, sizeof(g_cam.status), "Camera open failed (in use or privacy blocked): 0x%08lX", (unsigned long)hr);
        LeaveCriticalSection(&g_cam.lock);
        goto done;
    }

    MFCreateAttributes(&rattr, 1);
    if (rattr) IMFAttributes_SetUINT32(rattr, &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    hr = MFCreateSourceReaderFromMediaSource(source, rattr, &reader);
    if (FAILED(hr) || !reader) {
        EnterCriticalSection(&g_cam.lock);
        snprintf(g_cam.status, sizeof(g_cam.status), "CreateSourceReader failed: 0x%08lX", (unsigned long)hr);
        LeaveCriticalSection(&g_cam.lock);
        goto done;
    }

    hr = MFCreateMediaType(&req_type);
    if (SUCCEEDED(hr) && req_type) {
        IMFMediaType_SetGUID(req_type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
        IMFMediaType_SetGUID(req_type, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
        IMFSourceReader_SetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, req_type);
    }

    UINT32 fw = 640, fh = 480;
    if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur_type)) && cur_type) {
        UINT64 frame_sz = 0;
        if (SUCCEEDED(IMFMediaType_GetUINT64(cur_type, &MF_MT_FRAME_SIZE, &frame_sz))) {
            fw = (UINT32)(frame_sz >> 32);
            fh = (UINT32)(frame_sz & 0xFFFFFFFFu);
        }
    }
    if (fw == 0 || fh == 0) { fw = 640; fh = 480; }

    /* Create native Win32 live preview window */
    static int cls_reg = 0;
    if (!cls_reg) {
        WNDCLASSW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = cam_preview_wndproc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"BloodCamPreviewWnd";
        wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
        wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
        RegisterClassW(&wc);
        cls_reg = 1;
    }
    int win_w = (fw > 960) ? 960 : (int)fw;
    int win_h = (int)((double)win_w * (double)fh / (double)fw);
    if (win_h < 240) win_h = 240;
    hwnd = CreateWindowExW(WS_EX_TOPMOST, L"BloodCamPreviewWnd",
        L"Blood Camera Test — Live Preview (Press ESC or Close to Stop)",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT, win_w + 16, win_h + 40,
        NULL, NULL, GetModuleHandleW(NULL), NULL);
    g_cam.preview_hwnd = hwnd;

    EnterCriticalSection(&g_cam.lock);
    g_cam.width = fw;
    g_cam.height = fh;
    snprintf(g_cam.status, sizeof(g_cam.status), "Streaming %ux%u (%s)", fw, fh, dname);
    LeaveCriticalSection(&g_cam.lock);

    double fps_t0 = now_sec();
    uint64_t fps_cnt = 0;
    uint64_t total_frames = 0;

    while (!InterlockedCompareExchange(&g_cam.stop, 0, 0)) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (hwnd && !IsWindow(hwnd)) {
            InterlockedExchange(&g_cam.stop, 1);
            break;
        }

        DWORD stream_idx = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample *sample = NULL;
        hr = IMFSourceReader_ReadSample(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &stream_idx, &flags, &ts, &sample);
        if (FAILED(hr)) break;
        if (sample) {
            IMFMediaBuffer *mbuf = NULL;
            if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sample, &mbuf)) && mbuf) {
                BYTE *ptr = NULL;
                DWORD max_len = 0, cur_len = 0;
                if (SUCCEEDED(IMFMediaBuffer_Lock(mbuf, &ptr, &max_len, &cur_len)) && ptr && cur_len >= fw * fh * 4) {
                    total_frames++;
                    fps_cnt++;
                    /* Sample brightness across 256 pixels */
                    double luma_sum = 0.0;
                    uint32_t stride_px = (fw * fh) / 256;
                    if (stride_px < 1) stride_px = 1;
                    uint32_t lcnt = 0;
                    for (uint32_t px = 0; px < fw * fh; px += stride_px) {
                        uint32_t off = px * 4;
                        luma_sum += 0.114 * ptr[off] + 0.587 * ptr[off + 1] + 0.299 * ptr[off + 2];
                        lcnt++;
                    }
                    double avg_luma = (lcnt > 0) ? (luma_sum / (double)lcnt) : 0.0;

                    /* Draw frame into preview window */
                    if (hwnd && IsWindow(hwnd)) {
                        const uint8_t *draw_ptr = ptr;
                        LONG mirror_on = InterlockedCompareExchange(&g_cam.mirror, 0, 0);
                        size_t need = (size_t)fw * (size_t)fh * 4;
                        if (mirror_on) {
                            if (dib_cap < need) {
                                free(dib_buf);
                                dib_buf = (uint8_t *)malloc(need);
                                dib_cap = dib_buf ? need : 0;
                            }
                            if (dib_buf) {
                                for (uint32_t y = 0; y < fh; y++) {
                                    const uint32_t *src_row = (const uint32_t *)(ptr + (size_t)y * fw * 4);
                                    uint32_t *dst_row = (uint32_t *)(dib_buf + (size_t)y * fw * 4);
                                    for (uint32_t x = 0; x < fw; x++) {
                                        dst_row[x] = src_row[fw - 1 - x];
                                    }
                                }
                                draw_ptr = dib_buf;
                            }
                        }
                        HDC hdc = GetDC(hwnd);
                        if (hdc) {
                            RECT rc;
                            GetClientRect(hwnd, &rc);
                            BITMAPINFO bmi;
                            ZeroMemory(&bmi, sizeof(bmi));
                            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                            bmi.bmiHeader.biWidth = (LONG)fw;
                            bmi.bmiHeader.biHeight = -(LONG)fh; /* top-down */
                            bmi.bmiHeader.biPlanes = 1;
                            bmi.bmiHeader.biBitCount = 32;
                            bmi.bmiHeader.biCompression = BI_RGB;
                            SetStretchBltMode(hdc, HALFTONE);
                            StretchDIBits(hdc, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                                          0, 0, (int)fw, (int)fh, draw_ptr, &bmi, DIB_RGB_COLORS, SRCCOPY);
                            ReleaseDC(hwnd, hdc);
                        }
                    }

                    double now = now_sec();
                    double dt = now - fps_t0;
                    EnterCriticalSection(&g_cam.lock);
                    g_cam.frames = total_frames;
                    g_cam.avg_luma = avg_luma;
                    if (dt >= 0.5) {
                        g_cam.fps = (double)fps_cnt / dt;
                        fps_t0 = now;
                        fps_cnt = 0;
                    }
                    LeaveCriticalSection(&g_cam.lock);
                    IMFMediaBuffer_Unlock(mbuf);
                }
                IMFMediaBuffer_Release(mbuf);
            }
            IMFSample_Release(sample);
        }
    }

done:
    if (hwnd && IsWindow(hwnd)) DestroyWindow(hwnd);
    g_cam.preview_hwnd = NULL;
    free(dib_buf);
    if (cur_type) IMFMediaType_Release(cur_type);
    if (req_type) IMFMediaType_Release(req_type);
    if (reader) IMFSourceReader_Release(reader);
    if (rattr) IMFAttributes_Release(rattr);
    if (source) {
        IMFMediaSource_Shutdown(source);
        IMFMediaSource_Release(source);
    }
    if (devices) {
        for (UINT32 i = 0; i < count; i++) IMFActivate_Release(devices[i]);
        CoTaskMemFree(devices);
    }
    if (attr) IMFAttributes_Release(attr);
    MFShutdown();
    if (SUCCEEDED(hr_co)) CoUninitialize();
    InterlockedExchange(&g_cam.running, 0);
    return 0;
}

uint64_t hw_stress_camera_probe(uint8_t *buf, size_t cap) {
    HRESULT hr_co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    HRESULT hr_mf = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    int dev_cnt = 0;
    char dname[160] = "None detected";
    if (SUCCEEDED(hr_mf)) {
        IMFAttributes *attr = NULL;
        if (SUCCEEDED(MFCreateAttributes(&attr, 1)) && attr) {
            if (SUCCEEDED(IMFAttributes_SetGUID(attr, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))) {
                IMFActivate **devices = NULL;
                UINT32 count = 0;
                if (SUCCEEDED(MFEnumDeviceSources(attr, &devices, &count)) && devices) {
                    dev_cnt = (int)count;
                    if (count > 0) {
                        WCHAR *wname = NULL;
                        UINT32 wlen = 0;
                        if (SUCCEEDED(IMFActivate_GetAllocatedString(devices[0], &MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &wname, &wlen)) && wname) {
                            WideCharToMultiByte(CP_UTF8, 0, wname, -1, dname, sizeof(dname), NULL, NULL);
                            sanitize_field(dname);
                            trim_spaces(dname);
                            CoTaskMemFree(wname);
                        }
                    }
                    for (UINT32 i = 0; i < count; i++) IMFActivate_Release(devices[i]);
                    CoTaskMemFree(devices);
                }
            }
            IMFAttributes_Release(attr);
        }
        MFShutdown();
    }
    if (SUCCEEDED(hr_co)) CoUninitialize();

    char tmp[320];
    snprintf(tmp, sizeof(tmp), "count=%d\nname=%s\n", dev_cnt, dname);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

int32_t hw_stress_camera_start(int32_t mirror) {
    ensure_cam_lock();
    if (InterlockedCompareExchange(&g_cam.running, 0, 0) != 0) return 0;
    if (g_cam.thread) {
        WaitForSingleObject(g_cam.thread, 1500);
        CloseHandle(g_cam.thread);
        g_cam.thread = NULL;
    }
    EnterCriticalSection(&g_cam.lock);
    g_cam.width = 0;
    g_cam.height = 0;
    g_cam.fps = 0.0;
    g_cam.frames = 0;
    g_cam.avg_luma = 0.0;
    snprintf(g_cam.status, sizeof(g_cam.status), "Starting camera...");
    LeaveCriticalSection(&g_cam.lock);
    InterlockedExchange(&g_cam.mirror, mirror ? 1 : 0);
    InterlockedExchange(&g_cam.stop, 0);
    InterlockedExchange(&g_cam.running, 1);
    g_cam.thread = CreateThread(NULL, 0, camera_worker_proc, NULL, 0, NULL);
    return g_cam.thread ? 0 : -1;
}

void hw_stress_camera_set_mirror(int32_t mirror) {
    InterlockedExchange(&g_cam.mirror, mirror ? 1 : 0);
}

void hw_stress_camera_stop(void) {
    ensure_cam_lock();
    InterlockedExchange(&g_cam.stop, 1);
    if (g_cam.preview_hwnd) PostMessageW(g_cam.preview_hwnd, WM_CLOSE, 0, 0);
    if (g_cam.thread) {
        WaitForSingleObject(g_cam.thread, 3000);
        CloseHandle(g_cam.thread);
        g_cam.thread = NULL;
    }
    InterlockedExchange(&g_cam.running, 0);
}

uint64_t hw_stress_camera_poll(uint8_t *buf, size_t cap) {
    ensure_cam_lock();
    LONG run = InterlockedCompareExchange(&g_cam.running, 0, 0);
    EnterCriticalSection(&g_cam.lock);
    char tmp[512];
    snprintf(tmp, sizeof(tmp),
        "running=%ld\n"
        "count=%d\n"
        "name=%s\n"
        "status=%s\n"
        "width=%u\n"
        "height=%u\n"
        "fps=%.1f\n"
        "frames=%llu\n"
        "luma=%.1f\n",
        run, g_cam.device_count, g_cam.device_name, g_cam.status,
        g_cam.width, g_cam.height, g_cam.fps,
        (unsigned long long)g_cam.frames, g_cam.avg_luma);
    LeaveCriticalSection(&g_cam.lock);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

/* =========================================================================
 * Keyboard & Touchpad / Pointer Diagnostics (Process-Scoped Win32 Polling)
 * ========================================================================= */

static int is_our_process_foreground(void) {
    HWND fg = GetForegroundWindow();
    if (!fg) return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return (pid == GetCurrentProcessId()) ? 1 : 0;
}

/* Fills out[256]: 1 if VK is currently pressed while our app is focused, else 0 */
uint64_t hw_stress_poll_keyboard(uint8_t *buf, size_t cap) {
    if (cap < 256) return 0;
    if (!is_our_process_foreground()) {
        memset(buf, 0, 256);
        return 256;
    }
    for (int vk = 0; vk < 256; vk++) {
        SHORT st = GetAsyncKeyState(vk);
        buf[vk] = ((st & 0x8000) != 0) ? 1 : 0;
    }
    return 256;
}

static HHOOK g_wheel_hook = NULL;
static volatile LONG g_wheel_v = 0;
static volatile LONG g_wheel_h = 0;

static LRESULT CALLBACK thread_getmsg_wheel_hook(int code, WPARAM wp, LPARAM lp) {
    if (code >= 0 && wp == PM_REMOVE && lp) {
        MSG *m = (MSG *)lp;
        if (m->message == WM_MOUSEWHEEL) {
            short delta = GET_WHEEL_DELTA_WPARAM(m->wParam);
            InterlockedExchangeAdd(&g_wheel_v, (LONG)delta);
        } else if (m->message == WM_MOUSEHWHEEL) {
            short delta = GET_WHEEL_DELTA_WPARAM(m->wParam);
            InterlockedExchangeAdd(&g_wheel_h, (LONG)delta);
        }
    }
    return CallNextHookEx(g_wheel_hook, code, wp, lp);
}

static void ensure_wheel_hook(void) {
    if (!g_wheel_hook) {
        g_wheel_hook = SetWindowsHookExW(WH_GETMESSAGE, thread_getmsg_wheel_hook, NULL, GetCurrentThreadId());
    }
}

uint64_t hw_stress_poll_pointer(uint8_t *buf, size_t cap) {
    ensure_wheel_hook();
    int focused = is_our_process_foreground();
    POINT pt = {0, 0};
    GetCursorPos(&pt);
    int rel_x = 0, rel_y = 0, win_w = 1, win_h = 1;
    HWND fg = GetForegroundWindow();
    if (focused && fg) {
        POINT cpt = pt;
        ScreenToClient(fg, &cpt);
        RECT rc;
        GetClientRect(fg, &rc);
        rel_x = cpt.x;
        rel_y = cpt.y;
        win_w = (rc.right - rc.left) > 0 ? (rc.right - rc.left) : 1;
        win_h = (rc.bottom - rc.top) > 0 ? (rc.bottom - rc.top) : 1;
    }
    int lb = focused && ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
    int rb = focused && ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
    int mb = focused && ((GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0);
    LONG wv = InterlockedExchange(&g_wheel_v, 0);
    LONG wh = InterlockedExchange(&g_wheel_h, 0);

    char tmp[320];
    snprintf(tmp, sizeof(tmp),
        "focused=%d\n"
        "screen_x=%ld\n"
        "screen_y=%ld\n"
        "rel_x=%d\n"
        "rel_y=%d\n"
        "win_w=%d\n"
        "win_h=%d\n"
        "lb=%d\n"
        "rb=%d\n"
        "mb=%d\n"
        "wheel_v=%ld\n"
        "wheel_h=%ld\n",
        focused, (long)pt.x, (long)pt.y, rel_x, rel_y, win_w, win_h,
        lb, rb, mb, wv, wh);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

void hw_stress_diag_cleanup(void) {
    hw_stress_refresh_stop();
    hw_stress_camera_stop();
    if (g_wheel_hook) {
        UnhookWindowsHookEx(g_wheel_hook);
        g_wheel_hook = NULL;
    }
}

/* =========================================================================
 * Audio Diagnostics: Microphone (waveIn + 4s Loopback) & Speakers (L/R/Mono)
 * ========================================================================= */

typedef struct {
    volatile LONG running;
    volatile LONG stop;
    volatile LONG rec_active;
    volatile LONG play_active;
    CRITICAL_SECTION lock;
    int lock_init;
    HANDLE thread;
    HANDLE play_thread;
    int device_count;
    char device_name[160];
    char status[160];
    double rms_pct;
    double peak_pct;
    double max_peak_pct;
    double db_fs;
    int clipping;
    uint64_t buffers_captured;
    double wave[64];
    int16_t *rec_pcm;
    size_t rec_cap_samples;
    size_t rec_len_samples;
} MicCtx;

static MicCtx g_mic = {0};

static void ensure_mic_lock(void) {
    if (!g_mic.lock_init) {
        InitializeCriticalSection(&g_mic.lock);
        g_mic.lock_init = 1;
    }
}

uint64_t hw_stress_mic_probe(uint8_t *buf, size_t cap) {
    UINT n = waveInGetNumDevs();
    char dname[160] = "No microphone detected";
    if (n > 0) {
        WAVEINCAPSW caps;
        ZeroMemory(&caps, sizeof(caps));
        if (waveInGetDevCapsW(WAVE_MAPPER, &caps, sizeof(caps)) == MMSYSERR_NOERROR ||
            waveInGetDevCapsW(0, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            WideCharToMultiByte(CP_UTF8, 0, caps.szPname, -1, dname, sizeof(dname), NULL, NULL);
            sanitize_field(dname);
            trim_spaces(dname);
        } else {
            snprintf(dname, sizeof(dname), "Default Microphone");
        }
    }
    char tmp[320];
    snprintf(tmp, sizeof(tmp), "count=%u\nname=%s\n", (unsigned)n, dname);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

static DWORD WINAPI mic_worker_proc(LPVOID p) {
    (void)p;
    const DWORD sample_rate = 44100;
    const DWORD chunk_samples = 2205; /* 50 ms per buffer */
    const int num_bufs = 4;

    WAVEFORMATEX wf;
    ZeroMemory(&wf, sizeof(wf));
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 1;
    wf.nSamplesPerSec = sample_rate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 2;
    wf.nAvgBytesPerSec = sample_rate * 2;

    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    HWAVEIN hwi = NULL;
    MMRESULT mr = waveInOpen(&hwi, WAVE_MAPPER, &wf, (DWORD_PTR)ev, 0, CALLBACK_EVENT);
    if (mr != MMSYSERR_NOERROR || !hwi) {
        EnterCriticalSection(&g_mic.lock);
        snprintf(g_mic.status, sizeof(g_mic.status), "Failed to open microphone (err %u — check Windows Privacy settings)", (unsigned)mr);
        LeaveCriticalSection(&g_mic.lock);
        if (ev) CloseHandle(ev);
        InterlockedExchange(&g_mic.running, 0);
        return 0;
    }

    int16_t *bufs[4] = {0};
    WAVEHDR hdrs[4];
    ZeroMemory(hdrs, sizeof(hdrs));
    for (int i = 0; i < num_bufs; i++) {
        bufs[i] = (int16_t *)calloc(chunk_samples, sizeof(int16_t));
        hdrs[i].lpData = (LPSTR)bufs[i];
        hdrs[i].dwBufferLength = chunk_samples * sizeof(int16_t);
        waveInPrepareHeader(hwi, &hdrs[i], sizeof(WAVEHDR));
        waveInAddBuffer(hwi, &hdrs[i], sizeof(WAVEHDR));
    }

    EnterCriticalSection(&g_mic.lock);
    snprintf(g_mic.status, sizeof(g_mic.status), "Listening at 44.1 kHz 16-bit Mono (%s)", g_mic.device_name);
    LeaveCriticalSection(&g_mic.lock);

    waveInStart(hwi);

    while (!InterlockedCompareExchange(&g_mic.stop, 0, 0)) {
        WaitForSingleObject(ev, 80);
        for (int i = 0; i < num_bufs; i++) {
            if ((hdrs[i].dwFlags & WHDR_DONE) == 0) continue;
            DWORD samples = hdrs[i].dwBytesRecorded / 2;
            const int16_t *pcm = bufs[i];
            if (samples > 0) {
                double sum_sq = 0.0;
                int32_t peak_i = 0;
                for (DWORD s = 0; s < samples; s++) {
                    int32_t v = (int32_t)pcm[s];
                    int32_t av = v < 0 ? -v : v;
                    if (av > peak_i) peak_i = av;
                    double f = (double)v / 32768.0;
                    sum_sq += f * f;
                }
                double rms = sqrt(sum_sq / (double)samples);
                double peak = (double)peak_i / 32768.0;
                double rms_pct = rms * 100.0;
                double peak_pct = peak * 100.0;
                if (rms_pct > 100.0) rms_pct = 100.0;
                if (peak_pct > 100.0) peak_pct = 100.0;
                double db = (rms > 1e-6) ? (20.0 * log10(rms)) : -96.0;
                if (db < -96.0) db = -96.0;

                EnterCriticalSection(&g_mic.lock);
                g_mic.rms_pct = rms_pct;
                g_mic.peak_pct = peak_pct;
                if (peak_pct > g_mic.max_peak_pct) g_mic.max_peak_pct = peak_pct;
                g_mic.db_fs = db;
                g_mic.clipping = (peak_i >= 32500) ? 1 : 0;
                g_mic.buffers_captured++;
                /* Downsample 64 waveform bins */
                DWORD step = samples / 64;
                if (step < 1) step = 1;
                for (int b = 0; b < 64; b++) {
                    DWORD idx = (DWORD)b * step;
                    if (idx < samples) {
                        g_mic.wave[b] = (double)pcm[idx] / 32768.0;
                    }
                }
                /* Append to 4-second loopback buffer if recording */
                if (InterlockedCompareExchange(&g_mic.rec_active, 0, 0) && g_mic.rec_pcm) {
                    size_t avail = (g_mic.rec_len_samples < g_mic.rec_cap_samples)
                        ? (g_mic.rec_cap_samples - g_mic.rec_len_samples) : 0;
                    size_t to_copy = (samples < avail) ? (size_t)samples : avail;
                    if (to_copy > 0) {
                        memcpy(g_mic.rec_pcm + g_mic.rec_len_samples, pcm, to_copy * sizeof(int16_t));
                        g_mic.rec_len_samples += to_copy;
                    }
                    if (g_mic.rec_len_samples >= g_mic.rec_cap_samples) {
                        InterlockedExchange(&g_mic.rec_active, 0);
                        snprintf(g_mic.status, sizeof(g_mic.status), "Recorded 4.0s clip — press Play Recording to verify mic audio!");
                    }
                }
                LeaveCriticalSection(&g_mic.lock);
            }
            if (!InterlockedCompareExchange(&g_mic.stop, 0, 0)) {
                hdrs[i].dwFlags &= ~WHDR_DONE;
                waveInAddBuffer(hwi, &hdrs[i], sizeof(WAVEHDR));
            }
        }
    }

    waveInReset(hwi);
    for (int i = 0; i < num_bufs; i++) {
        waveInUnprepareHeader(hwi, &hdrs[i], sizeof(WAVEHDR));
        free(bufs[i]);
    }
    waveInClose(hwi);
    if (ev) CloseHandle(ev);
    InterlockedExchange(&g_mic.rec_active, 0);
    InterlockedExchange(&g_mic.running, 0);
    return 0;
}

static DWORD WINAPI mic_playback_proc(LPVOID p) {
    (void)p;
    EnterCriticalSection(&g_mic.lock);
    size_t len = g_mic.rec_len_samples;
    int16_t *copy = NULL;
    if (len > 0 && g_mic.rec_pcm) {
        copy = (int16_t *)malloc(len * sizeof(int16_t));
        if (copy) memcpy(copy, g_mic.rec_pcm, len * sizeof(int16_t));
    }
    LeaveCriticalSection(&g_mic.lock);
    if (!copy || len == 0) {
        free(copy);
        InterlockedExchange(&g_mic.play_active, 0);
        return 0;
    }

    WAVEFORMATEX wf;
    ZeroMemory(&wf, sizeof(wf));
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 1;
    wf.nSamplesPerSec = 44100;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 2;
    wf.nAvgBytesPerSec = 44100 * 2;

    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    HWAVEOUT hwo = NULL;
    if (waveOutOpen(&hwo, WAVE_MAPPER, &wf, (DWORD_PTR)ev, 0, CALLBACK_EVENT) == MMSYSERR_NOERROR && hwo) {
        WAVEHDR hdr;
        ZeroMemory(&hdr, sizeof(hdr));
        hdr.lpData = (LPSTR)copy;
        hdr.dwBufferLength = (DWORD)(len * sizeof(int16_t));
        waveOutPrepareHeader(hwo, &hdr, sizeof(WAVEHDR));
        waveOutWrite(hwo, &hdr, sizeof(WAVEHDR));
        while ((hdr.dwFlags & WHDR_DONE) == 0 && !InterlockedCompareExchange(&g_mic.stop, 0, 0)) {
            WaitForSingleObject(ev, 50);
        }
        waveOutReset(hwo);
        waveOutUnprepareHeader(hwo, &hdr, sizeof(WAVEHDR));
        waveOutClose(hwo);
    }
    if (ev) CloseHandle(ev);
    free(copy);
    InterlockedExchange(&g_mic.play_active, 0);
    return 0;
}

int32_t hw_stress_mic_start(void) {
    ensure_mic_lock();
    if (InterlockedCompareExchange(&g_mic.running, 0, 0) != 0) return 0;
    if (g_mic.thread) {
        WaitForSingleObject(g_mic.thread, 1500);
        CloseHandle(g_mic.thread);
        g_mic.thread = NULL;
    }
    UINT n = waveInGetNumDevs();
    char dname[160] = "Default Microphone";
    if (n > 0) {
        WAVEINCAPSW caps;
        ZeroMemory(&caps, sizeof(caps));
        if (waveInGetDevCapsW(WAVE_MAPPER, &caps, sizeof(caps)) == MMSYSERR_NOERROR ||
            waveInGetDevCapsW(0, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            WideCharToMultiByte(CP_UTF8, 0, caps.szPname, -1, dname, sizeof(dname), NULL, NULL);
            sanitize_field(dname);
            trim_spaces(dname);
        }
    }
    EnterCriticalSection(&g_mic.lock);
    g_mic.device_count = (int)n;
    snprintf(g_mic.device_name, sizeof(g_mic.device_name), "%s", dname);
    snprintf(g_mic.status, sizeof(g_mic.status), "Opening microphone...");
    g_mic.rms_pct = 0.0;
    g_mic.peak_pct = 0.0;
    g_mic.max_peak_pct = 0.0;
    g_mic.db_fs = -96.0;
    g_mic.clipping = 0;
    g_mic.buffers_captured = 0;
    memset(g_mic.wave, 0, sizeof(g_mic.wave));
    if (!g_mic.rec_pcm) {
        g_mic.rec_cap_samples = 44100 * 4; /* 4 seconds */
        g_mic.rec_pcm = (int16_t *)calloc(g_mic.rec_cap_samples, sizeof(int16_t));
    }
    LeaveCriticalSection(&g_mic.lock);
    InterlockedExchange(&g_mic.stop, 0);
    InterlockedExchange(&g_mic.rec_active, 0);
    InterlockedExchange(&g_mic.running, 1);
    g_mic.thread = CreateThread(NULL, 0, mic_worker_proc, NULL, 0, NULL);
    return g_mic.thread ? 0 : -1;
}

void hw_stress_mic_stop(void) {
    ensure_mic_lock();
    InterlockedExchange(&g_mic.stop, 1);
    InterlockedExchange(&g_mic.rec_active, 0);
    if (g_mic.thread) {
        WaitForSingleObject(g_mic.thread, 2000);
        CloseHandle(g_mic.thread);
        g_mic.thread = NULL;
    }
    if (g_mic.play_thread) {
        WaitForSingleObject(g_mic.play_thread, 2000);
        CloseHandle(g_mic.play_thread);
        g_mic.play_thread = NULL;
    }
    InterlockedExchange(&g_mic.running, 0);
    InterlockedExchange(&g_mic.play_active, 0);
}

int32_t hw_stress_mic_record(void) {
    ensure_mic_lock();
    if (!InterlockedCompareExchange(&g_mic.running, 0, 0)) {
        if (hw_stress_mic_start() != 0) return -1;
    }
    EnterCriticalSection(&g_mic.lock);
    g_mic.rec_len_samples = 0;
    snprintf(g_mic.status, sizeof(g_mic.status), "Recording 4.0s mic sample — speak now...");
    LeaveCriticalSection(&g_mic.lock);
    InterlockedExchange(&g_mic.rec_active, 1);
    return 0;
}

int32_t hw_stress_mic_playback(void) {
    ensure_mic_lock();
    if (InterlockedCompareExchange(&g_mic.play_active, 0, 0)) return 0;
    if (g_mic.play_thread) {
        WaitForSingleObject(g_mic.play_thread, 1000);
        CloseHandle(g_mic.play_thread);
        g_mic.play_thread = NULL;
    }
    EnterCriticalSection(&g_mic.lock);
    size_t len = g_mic.rec_len_samples;
    LeaveCriticalSection(&g_mic.lock);
    if (len == 0) return -1;
    InterlockedExchange(&g_mic.stop, 0);
    InterlockedExchange(&g_mic.play_active, 1);
    g_mic.play_thread = CreateThread(NULL, 0, mic_playback_proc, NULL, 0, NULL);
    return g_mic.play_thread ? 0 : -2;
}

uint64_t hw_stress_mic_poll(uint8_t *buf, size_t cap) {
    ensure_mic_lock();
    LONG run = InterlockedCompareExchange(&g_mic.running, 0, 0);
    LONG rec = InterlockedCompareExchange(&g_mic.rec_active, 0, 0);
    LONG play = InterlockedCompareExchange(&g_mic.play_active, 0, 0);
    EnterCriticalSection(&g_mic.lock);
    char tmp[2048];
    double rec_sec = (double)g_mic.rec_len_samples / 44100.0;
    int n = snprintf(tmp, sizeof(tmp),
        "running=%ld\n"
        "recording=%ld\n"
        "playing=%ld\n"
        "rec_sec=%.2f\n"
        "count=%d\n"
        "name=%s\n"
        "status=%s\n"
        "rms=%.1f\n"
        "peak=%.1f\n"
        "max_peak=%.1f\n"
        "dbfs=%.1f\n"
        "clipping=%d\n"
        "wave=",
        run, rec, play, rec_sec, g_mic.device_count, g_mic.device_name, g_mic.status,
        g_mic.rms_pct, g_mic.peak_pct, g_mic.max_peak_pct, g_mic.db_fs, g_mic.clipping);
    size_t pos = (n > 0) ? (size_t)n : 0;
    for (int i = 0; i < 64 && pos + 16 < sizeof(tmp); i++) {
        int m = snprintf(tmp + pos, sizeof(tmp) - pos, (i > 0) ? ",%.3f" : "%.3f", g_mic.wave[i]);
        if (m > 0) pos += (size_t)m;
    }
    if (pos + 2 < sizeof(tmp)) {
        tmp[pos++] = '\n';
        tmp[pos] = '\0';
    }
    LeaveCriticalSection(&g_mic.lock);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

/* --- Speakers Test (Left / Right / Mono / Auto L->R->Mono) --- */
typedef struct {
    volatile LONG playing;
    volatile LONG stop;
    CRITICAL_SECTION lock;
    int lock_init;
    HANDLE thread;
    int mode;      /* 1=Left, 2=Right, 3=Mono, 4=Auto L->R->Mono */
    int freq_hz;   /* 250, 440, 1000, or 0=Sweep */
    int volume_pct;
    double left_lvl;
    double right_lvl;
    char active_label[96];
    char device_name[160];
    int device_count;
} SpkCtx;

static SpkCtx g_spk = {0};

static void ensure_spk_lock(void) {
    if (!g_spk.lock_init) {
        InitializeCriticalSection(&g_spk.lock);
        g_spk.lock_init = 1;
    }
}

uint64_t hw_stress_spk_probe(uint8_t *buf, size_t cap) {
    UINT n = waveOutGetNumDevs();
    char dname[160] = "No audio output detected";
    if (n > 0) {
        WAVEOUTCAPSW caps;
        ZeroMemory(&caps, sizeof(caps));
        if (waveOutGetDevCapsW(WAVE_MAPPER, &caps, sizeof(caps)) == MMSYSERR_NOERROR ||
            waveOutGetDevCapsW(0, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            WideCharToMultiByte(CP_UTF8, 0, caps.szPname, -1, dname, sizeof(dname), NULL, NULL);
            sanitize_field(dname);
            trim_spaces(dname);
        } else {
            snprintf(dname, sizeof(dname), "Default Speakers");
        }
    }
    char tmp[320];
    snprintf(tmp, sizeof(tmp), "count=%u\nname=%s\n", (unsigned)n, dname);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

static void play_stereo_segment(HWAVEOUT hwo, HANDLE ev, double dur_sec, double freq_start, double freq_end,
                                double gain_l, double gain_r, double vol, const char *lbl) {
    const DWORD sr = 44100;
    DWORD total_frames = (DWORD)(dur_sec * (double)sr);
    if (total_frames < 100) total_frames = 100;
    int16_t *pcm = (int16_t *)malloc(total_frames * 2 * sizeof(int16_t));
    if (!pcm) return;

    double phase = 0.0;
    const double two_pi = 6.283185307179586;
    DWORD fade = sr / 40; /* 25 ms click-free fade in/out */
    if (fade > total_frames / 3) fade = total_frames / 3;

    for (DWORD i = 0; i < total_frames; i++) {
        double t_norm = (double)i / (double)total_frames;
        double f = freq_start + (freq_end - freq_start) * t_norm;
        phase += (two_pi * f) / (double)sr;
        double env = 1.0;
        if (i < fade) env = (double)i / (double)fade;
        else if (i > total_frames - fade) env = (double)(total_frames - i) / (double)fade;
        /* Pleasant warm tone: fundamental + subtle 2nd harmonic */
        double s = (0.85 * sin(phase) + 0.15 * sin(phase * 2.0)) * env * vol;
        int32_t lv = (int32_t)(s * gain_l * 28000.0);
        int32_t rv = (int32_t)(s * gain_r * 28000.0);
        if (lv > 32767) lv = 32767;
        if (lv < -32767) lv = -32767;
        if (rv > 32767) rv = 32767;
        if (rv < -32767) rv = -32767;
        pcm[i * 2] = (int16_t)lv;
        pcm[i * 2 + 1] = (int16_t)rv;
    }

    EnterCriticalSection(&g_spk.lock);
    g_spk.left_lvl = gain_l * vol * 100.0;
    g_spk.right_lvl = gain_r * vol * 100.0;
    snprintf(g_spk.active_label, sizeof(g_spk.active_label), "%s", lbl);
    LeaveCriticalSection(&g_spk.lock);

    WAVEHDR hdr;
    ZeroMemory(&hdr, sizeof(hdr));
    hdr.lpData = (LPSTR)pcm;
    hdr.dwBufferLength = total_frames * 2 * sizeof(int16_t);
    waveOutPrepareHeader(hwo, &hdr, sizeof(WAVEHDR));
    waveOutWrite(hwo, &hdr, sizeof(WAVEHDR));
    while ((hdr.dwFlags & WHDR_DONE) == 0 && !InterlockedCompareExchange(&g_spk.stop, 0, 0)) {
        WaitForSingleObject(ev, 40);
    }
    if (InterlockedCompareExchange(&g_spk.stop, 0, 0)) {
        waveOutReset(hwo);
    }
    waveOutUnprepareHeader(hwo, &hdr, sizeof(WAVEHDR));
    free(pcm);
}

static DWORD WINAPI spk_worker_proc(LPVOID p) {
    (void)p;
    WAVEFORMATEX wf;
    ZeroMemory(&wf, sizeof(wf));
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = 44100;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = 44100 * 4;

    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    HWAVEOUT hwo = NULL;
    if (waveOutOpen(&hwo, WAVE_MAPPER, &wf, (DWORD_PTR)ev, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR || !hwo) {
        EnterCriticalSection(&g_spk.lock);
        snprintf(g_spk.active_label, sizeof(g_spk.active_label), "Failed to open audio output device");
        LeaveCriticalSection(&g_spk.lock);
        if (ev) CloseHandle(ev);
        InterlockedExchange(&g_spk.playing, 0);
        return 0;
    }

    EnterCriticalSection(&g_spk.lock);
    int mode = g_spk.mode;
    int freq = g_spk.freq_hz;
    LeaveCriticalSection(&g_spk.lock);
    /* Always render at clean nominal reference level so Windows native system volume controls loudness */
    double vol = 0.85;

    double f0 = (freq > 0) ? (double)freq : 220.0;
    double f1 = (freq > 0) ? (double)freq : 1760.0;

    if (mode == 1) {
        play_stereo_segment(hwo, ev, 2.2, f0, f1, 1.0, 0.0, vol, "Playing LEFT Channel Only");
    } else if (mode == 2) {
        double rf0 = (freq == 440) ? 523.25 : f0;
        double rf1 = (freq == 440) ? 523.25 : f1;
        play_stereo_segment(hwo, ev, 2.2, rf0, rf1, 0.0, 1.0, vol, "Playing RIGHT Channel Only");
    } else if (mode == 3) {
        play_stereo_segment(hwo, ev, 2.2, f0, f1, 1.0, 1.0, vol, "Playing MONO (Both Channels Balanced)");
    } else {
        /* Auto L -> R -> Mono sequence */
        play_stereo_segment(hwo, ev, 1.5, f0, f1, 1.0, 0.0, vol, "Auto Sweep [1/3]: LEFT Channel");
        if (!InterlockedCompareExchange(&g_spk.stop, 0, 0)) {
            EnterCriticalSection(&g_spk.lock); g_spk.left_lvl = 0.0; g_spk.right_lvl = 0.0; LeaveCriticalSection(&g_spk.lock);
            Sleep(250);
        }
        if (!InterlockedCompareExchange(&g_spk.stop, 0, 0)) {
            double rf0 = (freq == 440) ? 523.25 : f0;
            double rf1 = (freq == 440) ? 523.25 : f1;
            play_stereo_segment(hwo, ev, 1.5, rf0, rf1, 0.0, 1.0, vol, "Auto Sweep [2/3]: RIGHT Channel");
        }
        if (!InterlockedCompareExchange(&g_spk.stop, 0, 0)) {
            EnterCriticalSection(&g_spk.lock); g_spk.left_lvl = 0.0; g_spk.right_lvl = 0.0; LeaveCriticalSection(&g_spk.lock);
            Sleep(250);
        }
        if (!InterlockedCompareExchange(&g_spk.stop, 0, 0)) {
            play_stereo_segment(hwo, ev, 1.6, f0, f1, 1.0, 1.0, vol, "Auto Sweep [3/3]: MONO (Both Channels)");
        }
    }

    waveOutClose(hwo);
    if (ev) CloseHandle(ev);

    EnterCriticalSection(&g_spk.lock);
    g_spk.left_lvl = 0.0;
    g_spk.right_lvl = 0.0;
    if (InterlockedCompareExchange(&g_spk.stop, 0, 0)) {
        snprintf(g_spk.active_label, sizeof(g_spk.active_label), "Stopped");
    } else {
        snprintf(g_spk.active_label, sizeof(g_spk.active_label), "Completed — ready for next channel test");
    }
    LeaveCriticalSection(&g_spk.lock);
    InterlockedExchange(&g_spk.playing, 0);
    return 0;
}

int32_t hw_stress_spk_play(int32_t mode, int32_t freq_hz, int32_t volume_pct) {
    ensure_spk_lock();
    /* Stop any current tone cleanly first */
    InterlockedExchange(&g_spk.stop, 1);
    if (g_spk.thread) {
        WaitForSingleObject(g_spk.thread, 1500);
        CloseHandle(g_spk.thread);
        g_spk.thread = NULL;
    }
    EnterCriticalSection(&g_spk.lock);
    g_spk.mode = mode;
    g_spk.freq_hz = freq_hz;
    g_spk.volume_pct = volume_pct;
    g_spk.left_lvl = 0.0;
    g_spk.right_lvl = 0.0;
    snprintf(g_spk.active_label, sizeof(g_spk.active_label), "Starting tone...");
    LeaveCriticalSection(&g_spk.lock);

    InterlockedExchange(&g_spk.stop, 0);
    InterlockedExchange(&g_spk.playing, 1);
    g_spk.thread = CreateThread(NULL, 0, spk_worker_proc, NULL, 0, NULL);
    return g_spk.thread ? 0 : -1;
}

void hw_stress_spk_stop(void) {
    ensure_spk_lock();
    InterlockedExchange(&g_spk.stop, 1);
    if (g_spk.thread) {
        WaitForSingleObject(g_spk.thread, 1500);
        CloseHandle(g_spk.thread);
        g_spk.thread = NULL;
    }
    InterlockedExchange(&g_spk.playing, 0);
}

static const GUID k_CLSID_MMDeviceEnumerator =
    { 0xBCDE0395u, 0xE52Fu, 0x467Cu, { 0x8Eu, 0x3Du, 0xC4u, 0x57u, 0x92u, 0x91u, 0x69u, 0x2Eu } };
static const GUID k_IID_IMMDeviceEnumerator =
    { 0xA95664D2u, 0x9614u, 0x4F35u, { 0xA7u, 0x46u, 0xDEu, 0x8Du, 0xB6u, 0x36u, 0x17u, 0xE6u } };
static const GUID k_IID_IAudioEndpointVolume =
    { 0x5CDF2C82u, 0x841Eu, 0x4546u, { 0x97u, 0x22u, 0x0Cu, 0xF7u, 0x40u, 0x78u, 0x22u, 0x9Au } };

static int access_native_master_vol(int set_pct, int mute_action, int *out_pct, int *out_muted) {
    if (out_pct) *out_pct = 50;
    if (out_muted) *out_muted = 0;

    HRESULT hr_com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int did_init = (hr_com == S_OK || hr_com == S_FALSE);

    int ok = 0;
    IMMDeviceEnumerator *en = NULL;
    if (SUCCEEDED(CoCreateInstance(&k_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                                   &k_IID_IMMDeviceEnumerator, (void **)&en)) && en) {
        IMMDevice *dev = NULL;
        if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev)) && dev) {
            IAudioEndpointVolume *ep = NULL;
            if (SUCCEEDED(IMMDevice_Activate(dev, &k_IID_IAudioEndpointVolume, CLSCTX_ALL, NULL, (void **)&ep)) && ep) {
                if (set_pct >= 0) {
                    int clamped = set_pct > 100 ? 100 : set_pct;
                    float sc = (float)clamped / 100.0f;
                    (void)IAudioEndpointVolume_SetMasterVolumeLevelScalar(ep, sc, NULL);
                    if (clamped > 0 && mute_action == -1) {
                        (void)IAudioEndpointVolume_SetMute(ep, FALSE, NULL);
                    }
                }
                if (mute_action == 0) {
                    (void)IAudioEndpointVolume_SetMute(ep, FALSE, NULL);
                } else if (mute_action == 1) {
                    (void)IAudioEndpointVolume_SetMute(ep, TRUE, NULL);
                } else if (mute_action == 2) {
                    BOOL cur_m = FALSE;
                    if (SUCCEEDED(IAudioEndpointVolume_GetMute(ep, &cur_m))) {
                        (void)IAudioEndpointVolume_SetMute(ep, cur_m ? FALSE : TRUE, NULL);
                    }
                }

                float cur_sc = 0.5f;
                BOOL cur_muted = FALSE;
                if (SUCCEEDED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(ep, &cur_sc))) {
                    int pct = (int)(cur_sc * 100.0f + 0.5f);
                    if (pct < 0) pct = 0;
                    if (pct > 100) pct = 100;
                    if (out_pct) *out_pct = pct;
                    ok = 1;
                }
                if (SUCCEEDED(IAudioEndpointVolume_GetMute(ep, &cur_muted))) {
                    if (out_muted) *out_muted = cur_muted ? 1 : 0;
                }
                IAudioEndpointVolume_Release(ep);
            }
            IMMDevice_Release(dev);
        }
        IMMDeviceEnumerator_Release(en);
    }

    if (did_init) CoUninitialize();
    return ok;
}

uint64_t hw_stress_spk_get_native_vol(uint8_t *buf, size_t cap) {
    int pct = 50, muted = 0;
    int ok = access_native_master_vol(-1, -1, &pct, &muted);
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "vol_pct=%d\nmuted=%d\nok=%d\n", pct, muted, ok);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

int32_t hw_stress_spk_set_native_vol(int32_t pct, int32_t mute_action) {
    int cur_pct = 50, cur_muted = 0;
    return access_native_master_vol(pct, mute_action, &cur_pct, &cur_muted) ? 0 : -1;
}

uint64_t hw_stress_spk_poll(uint8_t *buf, size_t cap) {
    ensure_spk_lock();
    LONG play = InterlockedCompareExchange(&g_spk.playing, 0, 0);
    int nvol = 50, nmuted = 0;
    int nok = access_native_master_vol(-1, -1, &nvol, &nmuted);
    EnterCriticalSection(&g_spk.lock);
    double l_lvl = (play && !nmuted) ? g_spk.left_lvl : 0.0;
    double r_lvl = (play && !nmuted) ? g_spk.right_lvl : 0.0;
    char tmp[420];
    snprintf(tmp, sizeof(tmp),
        "playing=%ld\n"
        "left=%.1f\n"
        "right=%.1f\n"
        "native_vol=%d\n"
        "native_muted=%d\n"
        "native_ok=%d\n"
        "label=%s\n",
        play, l_lvl, r_lvl, nvol, nmuted, nok, g_spk.active_label);
    LeaveCriticalSection(&g_spk.lock);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

void hw_stress_audio_cleanup(void) {
    hw_stress_mic_stop();
    hw_stress_spk_stop();
    if (g_mic.lock_init) {
        EnterCriticalSection(&g_mic.lock);
        free(g_mic.rec_pcm);
        g_mic.rec_pcm = NULL;
        g_mic.rec_len_samples = 0;
        g_mic.rec_cap_samples = 0;
        LeaveCriticalSection(&g_mic.lock);
    }
}

/* =========================================================================
 * PawnIO Ring-0 Status & Admin Relaunch (Replaces HWiNFO64)
 * ========================================================================= */

uint64_t hw_stress_init_pawnio(int32_t force_retry, uint8_t *buf, size_t cap) {
    init_pawnio_engine(force_retry ? 1 : 0);

    char mods[128] = "";
    if (g_pio.h_intel) strncat(mods, "IntelMSR ", sizeof(mods) - strlen(mods) - 1);
    if (g_pio.h_pch)   strncat(mods, "IntelPCH ", sizeof(mods) - strlen(mods) - 1);
    if (g_pio.h_amd)   strncat(mods, "AMDFamily17 ", sizeof(mods) - strlen(mods) - 1);
    if (g_pio.h_dell)  strncat(mods, "DellSMM ", sizeof(mods) - strlen(mods) - 1);
    trim_spaces(mods);

    char tmp[768];
    if (g_pio.status_code == 1) {
        snprintf(tmp, sizeof(tmp),
            "status=connected\ninstalled=1\npath=%s\nmsg=PawnIO Ring-0 v%u.%u.%u active (%s) — direct hardware MSR/SMM telemetry.\n",
            g_pio.dll_path,
            (unsigned)((g_pio.version >> 16) & 0xFFu),
            (unsigned)((g_pio.version >> 8) & 0xFFu),
            (unsigned)(g_pio.version & 0xFFu),
            mods[0] ? mods : "Core");
    } else if (g_pio.status_code == 2) {
        snprintf(tmp, sizeof(tmp),
            "status=needs_admin\ninstalled=1\npath=%s\nmsg=PawnIO driver v%u.%u.%u is installed, but Administrator privileges are required for Ring-0 CPU temps, VIDs, RAPL watts, and fan RPM. Click 'Restart as Admin'.\n",
            g_pio.dll_path,
            (unsigned)((g_pio.version >> 16) & 0xFFu),
            (unsigned)((g_pio.version >> 8) & 0xFFu),
            (unsigned)(g_pio.version & 0xFFu));
    } else if (g_pio.status_code == 0) {
        snprintf(tmp, sizeof(tmp),
            "status=not_found\ninstalled=0\npath=\nmsg=PawnIO driver not found. Install the signed PawnIO driver from pawnio.eu for direct Ring-0 CPU core temps, RAPL watts, and Dell fan RPM (using Windows native sensors meanwhile).\n");
    } else {
        snprintf(tmp, sizeof(tmp),
            "status=error\ninstalled=1\npath=%s\nmsg=PawnIO driver returned HRESULT 0x%08lX. Ensure the PawnIO service is running and launch as Administrator.\n",
            g_pio.dll_path, (unsigned long)g_pio.last_hr);
    }
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

int32_t hw_stress_relaunch_admin(void) {
    WCHAR exe_path[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe_path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return -1;
    WCHAR dir[MAX_PATH];
    wcscpy(dir, exe_path);
    WCHAR *sl = wcsrchr(dir, L'\\');
    if (sl) *sl = L'\0';
    HINSTANCE r = ShellExecuteW(NULL, L"runas", exe_path, NULL, dir, SW_SHOWNORMAL);
    return ((intptr_t)r > 32) ? 0 : -1;
}

typedef HRESULT (STDAPICALLTYPE *URLDownloadToFileW_fn)(void *, LPCWSTR, LPCWSTR, DWORD, void *);

typedef struct {
    CRITICAL_SECTION lock;
    int lock_init;
    volatile LONG running;
    volatile LONG done;
    volatile LONG ok;
    char msg[512];
} PawnIoInstallState;

static PawnIoInstallState g_pio_inst = {0};

static void pio_inst_ensure_lock(void) {
    if (!g_pio_inst.lock_init) {
        InitializeCriticalSection(&g_pio_inst.lock);
        g_pio_inst.lock_init = 1;
    }
}

static void pio_inst_set_msg(const char *s) {
    pio_inst_ensure_lock();
    EnterCriticalSection(&g_pio_inst.lock);
    snprintf(g_pio_inst.msg, sizeof(g_pio_inst.msg), "%s", s ? s : "");
    LeaveCriticalSection(&g_pio_inst.lock);
}

static DWORD WINAPI pio_install_worker(LPVOID arg) {
    (void)arg;
    WCHAR setup_path[MAX_PATH] = L"";
    int downloaded_temp = 0;

    /* 1. Prefer bundled PawnIO_setup.exe next to stress_suite.exe (supports offline USB use) */
    WCHAR exe_path[MAX_PATH] = L"";
    DWORD elen = GetModuleFileNameW(NULL, exe_path, MAX_PATH);
    if (elen > 0 && elen < MAX_PATH) {
        WCHAR *sl = wcsrchr(exe_path, L'\\');
        if (sl) {
            *(sl + 1) = L'\0';
            WCHAR cand[MAX_PATH];
            _snwprintf(cand, MAX_PATH, L"%sPawnIO_setup.exe", exe_path);
            DWORD attr = GetFileAttributesW(cand);
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                wcscpy(setup_path, cand);
            }
        }
    }

    /* 2. Otherwise download official signed PawnIO_setup.exe from GitHub Releases into %TEMP% */
    if (setup_path[0] == L'\0') {
        pio_inst_set_msg("Downloading official signed PawnIO_setup.exe from GitHub...");
        WCHAR tmp_dir[MAX_PATH] = L"";
        if (GetTempPathW(MAX_PATH, tmp_dir) == 0) {
            pio_inst_set_msg("Failed to locate Windows TEMP folder for PawnIO download.");
            InterlockedExchange(&g_pio_inst.ok, 0);
            InterlockedExchange(&g_pio_inst.done, 1);
            InterlockedExchange(&g_pio_inst.running, 0);
            return 0;
        }
        _snwprintf(setup_path, MAX_PATH, L"%sPawnIO_setup.exe", tmp_dir);
        DeleteFileW(setup_path);

        HMODULE h_urlmon = LoadLibraryA("urlmon.dll");
        URLDownloadToFileW_fn dl_fn = h_urlmon ? (URLDownloadToFileW_fn)GetProcAddress(h_urlmon, "URLDownloadToFileW") : NULL;
        if (!dl_fn) {
            if (h_urlmon) FreeLibrary(h_urlmon);
            pio_inst_set_msg("Could not load urlmon.dll — download manually from pawnio.eu.");
            InterlockedExchange(&g_pio_inst.ok, 0);
            InterlockedExchange(&g_pio_inst.done, 1);
            InterlockedExchange(&g_pio_inst.running, 0);
            return 0;
        }

        const WCHAR *url = L"https://github.com/namazso/PawnIO.Setup/releases/latest/download/PawnIO_setup.exe";
        HRESULT hr = dl_fn(NULL, url, setup_path, 0, NULL);
        FreeLibrary(h_urlmon);

        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (FAILED(hr) || !GetFileAttributesExW(setup_path, GetFileExInfoStandard, &fad) || fad.nFileSizeLow < 500000u) {
            DeleteFileW(setup_path);
            char em[256];
            snprintf(em, sizeof(em), "Download failed (0x%08lX). Check internet or download from pawnio.eu.", (unsigned long)hr);
            pio_inst_set_msg(em);
            InterlockedExchange(&g_pio_inst.ok, 0);
            InterlockedExchange(&g_pio_inst.done, 1);
            InterlockedExchange(&g_pio_inst.running, 0);
            return 0;
        }
        downloaded_temp = 1;
    }

    /* 3. Execute official installer silently: PawnIO_setup.exe -install -silent */
    pio_inst_set_msg("Installing PawnIO Ring-0 driver silently...");
    WCHAR cmd[MAX_PATH + 64];
    _snwprintf(cmd, MAX_PATH + 64, L"\"%s\" -install -silent", setup_path);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    BOOL started = CreateProcessW(setup_path, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (!started) {
        DWORD err = GetLastError();
        if (downloaded_temp) DeleteFileW(setup_path);
        char em[256];
        snprintf(em, sizeof(em), "Failed to launch PawnIO_setup.exe (Win32 error %lu). Ensure app is running as Administrator.", (unsigned long)err);
        pio_inst_set_msg(em);
        InterlockedExchange(&g_pio_inst.ok, 0);
        InterlockedExchange(&g_pio_inst.done, 1);
        InterlockedExchange(&g_pio_inst.running, 0);
        return 0;
    }

    DWORD wr = WaitForSingleObject(pi.hProcess, 60000);
    DWORD exit_code = 1;
    if (wr == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exit_code);
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (downloaded_temp) DeleteFileW(setup_path);

    if (wr != WAIT_OBJECT_0 || exit_code != 0) {
        char em[256];
        snprintf(em, sizeof(em), "PawnIO installer returned code %lu. You can also run PawnIO_setup.exe manually from pawnio.eu.", (unsigned long)exit_code);
        pio_inst_set_msg(em);
        InterlockedExchange(&g_pio_inst.ok, 0);
        InterlockedExchange(&g_pio_inst.done, 1);
        InterlockedExchange(&g_pio_inst.running, 0);
        return 0;
    }

    /* 4. Re-initialize PawnIO Ring-0 engine live (no app restart needed) */
    Sleep(400);
    init_pawnio_engine(1);
    if (g_pio.status_code == 1) {
        pio_inst_set_msg("PawnIO Ring-0 installed and connected! Live hardware MSR/SMM telemetry is now active.");
        InterlockedExchange(&g_pio_inst.ok, 1);
    } else if (g_pio.status_code == 2) {
        pio_inst_set_msg("PawnIO installed! Restart Blood Stress Suite as Administrator to connect.");
        InterlockedExchange(&g_pio_inst.ok, 1);
    } else {
        pio_inst_set_msg("PawnIO installer finished, but driver is not active yet — click Re-Check or restart.");
        InterlockedExchange(&g_pio_inst.ok, 0);
    }
    InterlockedExchange(&g_pio_inst.done, 1);
    InterlockedExchange(&g_pio_inst.running, 0);
    return 0;
}

int32_t hw_stress_install_pawnio_start(void) {
    pio_inst_ensure_lock();
    if (InterlockedCompareExchange(&g_pio_inst.running, 1, 0) != 0) return 0;
    InterlockedExchange(&g_pio_inst.done, 0);
    InterlockedExchange(&g_pio_inst.ok, 0);
    pio_inst_set_msg("Preparing PawnIO driver installation...");
    HANDLE th = CreateThread(NULL, 0, pio_install_worker, NULL, 0, NULL);
    if (!th) {
        InterlockedExchange(&g_pio_inst.running, 0);
        InterlockedExchange(&g_pio_inst.done, 1);
        pio_inst_set_msg("Failed to start background installer thread.");
        return -1;
    }
    CloseHandle(th);
    return 0;
}

uint64_t hw_stress_install_pawnio_poll(uint8_t *buf, size_t cap) {
    pio_inst_ensure_lock();
    LONG run = InterlockedCompareExchange(&g_pio_inst.running, 0, 0);
    LONG dn  = InterlockedCompareExchange(&g_pio_inst.done, 0, 0);
    LONG ok  = InterlockedCompareExchange(&g_pio_inst.ok, 0, 0);
    char msg[512];
    EnterCriticalSection(&g_pio_inst.lock);
    snprintf(msg, sizeof(msg), "%s", g_pio_inst.msg);
    LeaveCriticalSection(&g_pio_inst.lock);
    char tmp[640];
    snprintf(tmp, sizeof(tmp), "running=%ld\ndone=%ld\nok=%ld\nmsg=%s\n", run, dn, ok, msg);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}

/* =========================================================================
 * Custom Frameless Window Titlebar & Controls (Win32 + Blood UI Unified Bar)
 * ========================================================================= */

extern void    *blood_win_hwnd_for_host(uint64_t host);
extern uint32_t blood_win_set_titlebar(
    void *hwnd, float height_pt, uint32_t flags,
    const float *client_rects_xywh, uint32_t rect_count
);

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_DONOTROUND
#define DWMWCP_DONOTROUND 1
#endif

static void icon_fill_rect(uint32_t *px, int sz, int x0, int y0, int x1, int y1, uint32_t bgra) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > sz) x1 = sz;
    if (y1 > sz) y1 = sz;
    for (int y = y0; y < y1; y++) {
        uint32_t *row = px + y * sz;
        for (int x = x0; x < x1; x++) row[x] = bgra;
    }
}

static void icon_draw_seg(uint32_t *px, int sz, float x0, float y0, float x1, float y1, float half_w, uint32_t bgra) {
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    int steps = (int)(len * 2.0f) + 2;
    int r = (int)ceilf(half_w);
    for (int i = 0; i <= steps; i++) {
        float t = (float)i / (float)steps;
        int cx = (int)lroundf(x0 + dx * t);
        int cy = (int)lroundf(y0 + dy * t);
        icon_fill_rect(px, sz, cx - r, cy - r, cx + r + 1, cy + r + 1, bgra);
    }
}

static HICON create_app_hicon(int sz) {
    BITMAPV5HEADER bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = sz;
    bi.bV5Height = -sz; /* top-down DIB */
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask   = 0x00FF0000u;
    bi.bV5GreenMask = 0x0000FF00u;
    bi.bV5BlueMask  = 0x000000FFu;
    bi.bV5AlphaMask = 0xFF000000u;

    uint32_t *px = NULL;
    HDC hdc = GetDC(NULL);
    HBITMAP hbm_col = CreateDIBSection(hdc, (BITMAPINFO *)&bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    ReleaseDC(NULL, hdc);
    if (!hbm_col || !px) return NULL;

    /* Solid 100% opaque BGRA colors matching theme.blood */
    const uint32_t c_bg     = 0xFF0D1117u;
    const uint32_t c_surf   = 0xFF161B22u;
    const uint32_t c_cobalt = 0xFF2563EBu;
    const uint32_t c_sky    = 0xFF38BDF8u;
    const uint32_t c_white  = 0xFFF0F6FCu;
    const uint32_t c_green  = 0xFF22C55Eu;

    float s = (float)sz;
    icon_fill_rect(px, sz, 0, 0, sz, sz, c_bg);

    int b0 = (int)lroundf(s * 0.125f);
    int b1 = sz - b0;
    int fw = (int)lroundf(s * 0.08f);
    if (fw < 1) fw = 1;
    int pw = (int)lroundf(s * 0.095f);
    if (pw < 2) pw = 2;
    int p1 = (int)lroundf(s * 0.34f) - pw / 2;
    int p2 = (int)lroundf(s * 0.66f) - pw / 2;

    /* 2 contact pins per edge */
    icon_fill_rect(px, sz, p1, 0, p1 + pw, b0, c_sky);
    icon_fill_rect(px, sz, p2, 0, p2 + pw, b0, c_sky);
    icon_fill_rect(px, sz, p1, b1, p1 + pw, sz, c_sky);
    icon_fill_rect(px, sz, p2, b1, p2 + pw, sz, c_sky);
    icon_fill_rect(px, sz, 0, p1, b0, p1 + pw, c_sky);
    icon_fill_rect(px, sz, 0, p2, b0, p2 + pw, c_sky);
    icon_fill_rect(px, sz, b1, p1, sz, p1 + pw, c_sky);
    icon_fill_rect(px, sz, b1, p2, sz, p2 + pw, c_sky);

    /* Cobalt chip frame + dark slate core */
    icon_fill_rect(px, sz, b0, b0, b1, b1, c_cobalt);
    icon_fill_rect(px, sz, b0 + fw, b0 + fw, b1 - fw, b1 - fw, c_surf);

    /* Telemetry pulse waveform */
    float hw = s * 0.036f;
    if (hw < 0.45f) hw = 0.45f;
    icon_draw_seg(px, sz, s * 0.21f, s * 0.56f, s * 0.34f, s * 0.56f, hw, c_sky);
    icon_draw_seg(px, sz, s * 0.34f, s * 0.56f, s * 0.44f, s * 0.29f, hw, c_white);
    icon_draw_seg(px, sz, s * 0.44f, s * 0.29f, s * 0.56f, s * 0.74f, hw, c_white);
    icon_draw_seg(px, sz, s * 0.56f, s * 0.74f, s * 0.67f, s * 0.44f, hw, c_sky);
    icon_draw_seg(px, sz, s * 0.67f, s * 0.44f, s * 0.79f, s * 0.56f, hw, c_sky);

    /* Top-right green health LED */
    int ls = (int)lroundf(s * 0.125f);
    if (ls < 2) ls = 2;
    int lx = (int)lroundf(s * 0.66f);
    int ly = (int)lroundf(s * 0.22f);
    icon_fill_rect(px, sz, lx, ly, lx + ls, ly + ls, c_green);

    HBITMAP hbm_mask = CreateBitmap(sz, sz, 1, 1, NULL);
    ICONINFO ii;
    ZeroMemory(&ii, sizeof(ii));
    ii.fIcon = TRUE;
    ii.hbmColor = hbm_col;
    ii.hbmMask = hbm_mask;
    HICON hi = CreateIconIndirect(&ii);
    DeleteObject(hbm_col);
    if (hbm_mask) DeleteObject(hbm_mask);
    return hi;
}

static HICON g_app_icon_sm = NULL;
static HICON g_app_icon_lg = NULL;
static int   g_app_icon_applied = 0;

int32_t hw_stress_win_configure_titlebar(uint64_t host, float titlebar_h, float win_w, float action_area_w) {
    HWND hwnd = (HWND)blood_win_hwnd_for_host(host);
    if (!hwnd) return -1;

    if (!g_app_icon_applied) {
        g_app_icon_applied = 1;
        g_app_icon_sm = create_app_hicon(16);
        g_app_icon_lg = create_app_hicon(48);
        if (g_app_icon_sm) {
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_app_icon_sm);
            SetClassLongPtrW(hwnd, GCLP_HICONSM, (LONG_PTR)g_app_icon_sm);
        }
        if (g_app_icon_lg) {
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_app_icon_lg);
            SetClassLongPtrW(hwnd, GCLP_HICON, (LONG_PTR)g_app_icon_lg);
        }
    }

    /* Enforce 0-radius sharp outer window corners on Windows 11 */
    int corner = DWMWCP_DONOTROUND;
    (void)DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    /* Reserve top-right 138pt for native HTMIN/HTMAX/HTCLOSE and mark the action buttons beside them HTCLIENT */
    const float caption_btns_w = 138.0f;
    float rect_x = win_w - caption_btns_w - action_area_w;
    if (rect_x < 0.0f) rect_x = 0.0f;
    float rect_w = action_area_w;
    if (rect_x + rect_w > win_w) rect_w = win_w - rect_x;
    if (rect_w < 0.0f) rect_w = 0.0f;

    float client_rect[4] = { rect_x, 0.0f, rect_w, titlebar_h };
    /* 0x1u == BLOOD_WIN_TITLEBAR_CUSTOM_BUTTONS: hide translucent host caption buttons, keep HTMIN/MAX/CLOSE hit-test */
    uint32_t ok = blood_win_set_titlebar(hwnd, titlebar_h, 0x1u, client_rect, rect_w > 0.0f ? 1u : 0u);
    return ok ? 0 : -1;
}

void hw_stress_win_minimize(uint64_t host) {
    HWND hwnd = (HWND)blood_win_hwnd_for_host(host);
    if (hwnd) ShowWindow(hwnd, SW_MINIMIZE);
}

void hw_stress_win_max_restore(uint64_t host) {
    HWND hwnd = (HWND)blood_win_hwnd_for_host(host);
    if (!hwnd) return;
    ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
}

uint32_t hw_stress_win_query_state(uint64_t host) {
    HWND hwnd = (HWND)blood_win_hwnd_for_host(host);
    if (!hwnd) return 0u;
    uint32_t bits = 0u;
    if (IsZoomed(hwnd)) bits |= 1u;
    if ((GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME) == 0) bits |= 2u;
    return bits;
}

/* =========================================================================
 * Windows Processor Performance Boost Mode (Dynamic PowrProf.dll, Non-Admin)
 * ========================================================================= */

typedef DWORD (WINAPI *PowerGetActiveScheme_fn)(HKEY, GUID **);
typedef DWORD (WINAPI *PowerReadACValueIndex_fn)(HKEY, const GUID *, const GUID *, const GUID *, LPDWORD);
typedef DWORD (WINAPI *PowerWriteACValueIndex_fn)(HKEY, const GUID *, const GUID *, const GUID *, DWORD);
typedef DWORD (WINAPI *PowerWriteDCValueIndex_fn)(HKEY, const GUID *, const GUID *, const GUID *, DWORD);
typedef DWORD (WINAPI *PowerSetActiveScheme_fn)(HKEY, const GUID *);

static const GUID k_sub_processor = { 0x54533251, 0x82be, 0x4824, { 0x96, 0xc1, 0x47, 0xb6, 0x0b, 0x74, 0x0d, 0x00 } };
static const GUID k_perf_boost    = { 0xbe337238, 0x0d82, 0x4146, { 0xa9, 0x60, 0x4f, 0x37, 0x49, 0xd4, 0x70, 0xc7 } };

typedef struct {
    int tried;
    int ok;
    PowerGetActiveScheme_fn get_active;
    PowerReadACValueIndex_fn read_ac;
    PowerWriteACValueIndex_fn write_ac;
    PowerWriteDCValueIndex_fn write_dc;
    PowerSetActiveScheme_fn set_active;
} PowrProfApi;

static PowrProfApi g_pp = {0};

static int ensure_powrprof(void) {
    if (g_pp.tried) return g_pp.ok;
    g_pp.tried = 1;
    HMODULE h = LoadLibraryA("powrprof.dll");
    if (!h) return 0;
    g_pp.get_active = (PowerGetActiveScheme_fn)GetProcAddress(h, "PowerGetActiveScheme");
    g_pp.read_ac    = (PowerReadACValueIndex_fn)GetProcAddress(h, "PowerReadACValueIndex");
    g_pp.write_ac   = (PowerWriteACValueIndex_fn)GetProcAddress(h, "PowerWriteACValueIndex");
    g_pp.write_dc   = (PowerWriteDCValueIndex_fn)GetProcAddress(h, "PowerWriteDCValueIndex");
    g_pp.set_active = (PowerSetActiveScheme_fn)GetProcAddress(h, "PowerSetActiveScheme");
    g_pp.ok = (g_pp.get_active && g_pp.read_ac && g_pp.write_ac && g_pp.write_dc && g_pp.set_active) ? 1 : 0;
    return g_pp.ok;
}

int32_t hw_stress_get_boost_mode(void) {
    if (!ensure_powrprof()) return -1;
    GUID *scheme = NULL;
    if (g_pp.get_active(NULL, &scheme) != ERROR_SUCCESS || !scheme) return -1;
    DWORD idx = 0;
    DWORD rc = g_pp.read_ac(NULL, scheme, &k_sub_processor, &k_perf_boost, &idx);
    LocalFree(scheme);
    return (rc == ERROR_SUCCESS) ? (int32_t)idx : -1;
}

int32_t hw_stress_set_boost_mode(int32_t mode) {
    if (mode < 0 || mode > 6) return -1;
    if (!ensure_powrprof()) return -1;
    GUID *scheme = NULL;
    if (g_pp.get_active(NULL, &scheme) != ERROR_SUCCESS || !scheme) return -1;
    DWORD rc1 = g_pp.write_ac(NULL, scheme, &k_sub_processor, &k_perf_boost, (DWORD)mode);
    DWORD rc2 = g_pp.write_dc(NULL, scheme, &k_sub_processor, &k_perf_boost, (DWORD)mode);
    DWORD rc3 = g_pp.set_active(NULL, scheme);
    LocalFree(scheme);
    return (rc1 == ERROR_SUCCESS && rc2 == ERROR_SUCCESS && rc3 == ERROR_SUCCESS) ? 0 : -1;
}

/* =========================================================================
 * Portable Runtime Directories (EXE dir, Documents\BloodStressSuite, %TEMP%)
 * ========================================================================= */

static void strip_trailing_slash(char *s) {
    size_t n = strlen(s);
    while (n > 3 && (s[n - 1] == '\\' || s[n - 1] == '/')) {
        s[--n] = '\0';
    }
}

uint64_t hw_stress_get_runtime_paths(uint8_t *buf, size_t cap) {
    char exe_dir[MAX_PATH] = ".";
    DWORD elen = GetModuleFileNameA(NULL, exe_dir, MAX_PATH);
    if (elen > 0 && elen < MAX_PATH) {
        char *slash = strrchr(exe_dir, '\\');
        if (slash) *slash = '\0';
        strip_trailing_slash(exe_dir);
    }

    char temp_dir[MAX_PATH] = ".";
    DWORD tlen = GetTempPathA(MAX_PATH, temp_dir);
    if (tlen > 0 && tlen < MAX_PATH) {
        strip_trailing_slash(temp_dir);
    } else {
        snprintf(temp_dir, sizeof(temp_dir), "%s", exe_dir);
    }

    char report_dir[MAX_PATH] = "";
    char user_prof[MAX_PATH] = "";
    DWORD ulen = GetEnvironmentVariableA("USERPROFILE", user_prof, MAX_PATH);
    if (ulen > 0 && ulen < MAX_PATH - 40) {
        strip_trailing_slash(user_prof);
        char docs_dir[MAX_PATH];
        snprintf(docs_dir, sizeof(docs_dir), "%s\\Documents", user_prof);
        DWORD attr = GetFileAttributesA(docs_dir);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            char suite_dir[MAX_PATH];
            snprintf(suite_dir, sizeof(suite_dir), "%s\\BloodStressSuite", docs_dir);
            if (CreateDirectoryA(suite_dir, NULL) || GetLastError() == ERROR_ALREADY_EXISTS) {
                snprintf(report_dir, sizeof(report_dir), "%s", suite_dir);
            }
        }
    }
    if (report_dir[0] == '\0') {
        snprintf(report_dir, sizeof(report_dir), "%s", temp_dir);
    }

    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "exe_dir=%s\nreport_dir=%s\ntemp_dir=%s\n", exe_dir, report_dir, temp_dir);
    return (uint64_t)append_str(buf, cap, 0, tmp);
}
