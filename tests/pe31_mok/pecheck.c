/* WinPE 3.1 setup and read-only firmware checks for disposable QEMU disks. */
/* A test helper for x64 WinPE 3.1. Never changes firmware variables. */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <winioctl.h>
#include <string.h>
#include <stdio.h>

__declspec(dllimport) HANDLE WINAPI WIMCreateFile(PCWSTR,DWORD,DWORD,DWORD,DWORD,PDWORD);
__declspec(dllimport) BOOL WINAPI WIMSetTemporaryPath(HANDLE,PCWSTR);
__declspec(dllimport) HANDLE WINAPI WIMLoadImage(HANDLE,DWORD);
__declspec(dllimport) BOOL WINAPI WIMApplyImage(HANDLE,PCWSTR,DWORD);
__declspec(dllimport) BOOL WINAPI WIMCloseHandle(HANDLE);

static int fail(const char *where) {
    printf("ERROR %s %lu\n", where, GetLastError());
    return 1;
}

static int check_boot(void) {
    const char *global = "{8BE4DF61-93CA-11D2-AA0D-00E098032B8C}";
    HANDLE token;
    TOKEN_PRIVILEGES priv = {0};
    BYTE secure = 0xff, setup = 0xff;
    char system[MAX_PATH], device[512];
    if (GetWindowsDirectoryA(system, sizeof(system)) < 3) return fail("WindowsDirectory");
    system[2] = 0;
    if (!QueryDosDeviceA(system, device, sizeof(device))) return fail("QueryDosDevice");
    printf("BOOT_VOLUME %s %s\n", system, device);
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES|TOKEN_QUERY, &token))
        return fail("OpenProcessToken");
    priv.PrivilegeCount = 1;
    priv.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (!LookupPrivilegeValueA(NULL, "SeSystemEnvironmentPrivilege", &priv.Privileges[0].Luid) ||
        !AdjustTokenPrivileges(token, FALSE, &priv, 0, NULL, NULL) || GetLastError()!=ERROR_SUCCESS)
        return fail("AdjustTokenPrivileges");
    CloseHandle(token);
    if (GetFirmwareEnvironmentVariableA("SecureBoot",global,&secure,1) != 1) return fail("SecureBoot");
    if (GetFirmwareEnvironmentVariableA("SetupMode",global,&setup,1) != 1) return fail("SetupMode");
    printf("SecureBoot=%u SetupMode=%u\n", secure, setup);
    if (secure != 1 || setup != 0) return 1;
    if (strncmp(device, "\\Device\\HarddiskVolume", strlen("\\Device\\HarddiskVolume"))) return 0; /* Setup RAM disk. */

    WORD current, order[128], next;
    if (GetFirmwareEnvironmentVariableA("BootCurrent", global, &current, sizeof(current)) != sizeof(current))
        return fail("BootCurrent");
    if (GetFirmwareEnvironmentVariableA("BootNext", global, &next, sizeof(next)) ||
        GetLastError() != ERROR_ENVVAR_NOT_FOUND) return fail("Expected no BootNext");
    DWORD size = GetFirmwareEnvironmentVariableA("BootOrder", global, order, sizeof(order));
    if (!size || size % sizeof(WORD)) return fail("BootOrder");
    printf("BootCurrent=%04X BootOrder=", current);
    for (DWORD i = 0; i < size / sizeof(WORD); i++)
        printf("%s%04X", i ? "," : "", order[i]);
    puts("");
    return 0;
}

/* The runner writes a unique marker into an otherwise empty 3 GiB image.
   Read it back before DiskPart may create any partitions. */
static int check_disk(const char *number, const char *marker) {
    GET_LENGTH_INFORMATION len = {0};
    DWORD count = 0;
    char sector[512] = {0};
    char name[] = "\\\\.\\PhysicalDrive0";
    if (strcmp(number,"0") && strcmp(number,"1")) return 1;
    name[sizeof(name)-2] = number[0];
    HANDLE disk = CreateFileA(name, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (disk==INVALID_HANDLE_VALUE) return fail(name);
    if (!DeviceIoControl(disk, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &len, sizeof(len), &count, NULL))
        return fail("drive length");
    if (len.Length.QuadPart != (3LL<<30) || strlen(marker)!=32) {
        CloseHandle(disk);
        return 1;
    }
    if (SetFilePointer(disk, 524288, NULL, FILE_BEGIN)!=524288 ||
        !ReadFile(disk, sector, sizeof(sector), &count, NULL) || count!=sizeof(sector)) return fail("read sector");
    CloseHandle(disk);
    return memcmp(sector,marker,32)!=0;
}

static int apply(const char *source) {
    WCHAR path[] = L"?:\\sources\\boot.wim";
    if (strlen(source)!=2 || source[1]!=':') return 1;
    path[0] = (WCHAR)source[0];
    HANDLE wim = WIMCreateFile(path, GENERIC_READ, OPEN_EXISTING, 0, 0, NULL);
    if (!wim || wim==INVALID_HANDLE_VALUE) return fail("WIMCreateFile");
    if (!WIMSetTemporaryPath(wim, L"W:\\scratch")) return fail("WIMSetTemporaryPath");
    HANDLE image = WIMLoadImage(wim,1);
    if (!image) return fail("WIMLoadImage");
    if (!WIMApplyImage(image,L"W:\\",0)) return fail("WIMApplyImage");
    WIMCloseHandle(image);
    WIMCloseHandle(wim);
    puts("WIM applied");
    return 0;
}

int main(int argc, char **argv) {
    if (argc==2 && !strcmp(argv[1],"boot")) return check_boot();
    if (argc==4 && !strcmp(argv[1],"check")) return check_disk(argv[2],argv[3]);
    if (argc==3 && !strcmp(argv[1],"apply")) return apply(argv[2]);
    return 1;
}
