#![allow(non_camel_case_types)]
//! Dynamic, zero-WDK-dependency Windows WinUSB wrapper (`winusb.dll` loaded at runtime).
//!
//! Used by `Xbox360Transport` (XUSB) and `XboxOneTransport` (GIP) when the user binds
//! their Xbox Disney Infinity Base to WinUSB (e.g., via Zadig).
//! Also provides USB PnP diagnostics to detect Xbox bases that are plugged in *without*
//! WinUSB bound yet, so the launcher UI can display a helpful setup hint.

use std::ffi::c_void;
use std::ptr;
use std::time::Duration;

use crate::transport::{BaseFamily, TransportError};

type HANDLE = *mut c_void;
type HMODULE = *mut c_void;
type HDEVINFO = *mut c_void;
type WINUSB_INTERFACE_HANDLE = *mut c_void;
type BOOL = i32;
type DWORD = u32;
type UCHAR = u8;
type ULONG = u32;
type USHORT = u16;

const INVALID_HANDLE_VALUE: HANDLE = -1isize as HANDLE;
const GENERIC_READ: DWORD = 0x8000_0000;
const GENERIC_WRITE: DWORD = 0x4000_0000;
const FILE_SHARE_READ: DWORD = 0x0000_0001;
const FILE_SHARE_WRITE: DWORD = 0x0000_0002;
const OPEN_EXISTING: DWORD = 3;
const FILE_FLAG_OVERLAPPED: DWORD = 0x4000_0000;

const DIGCF_PRESENT: DWORD = 0x0000_0002;
const DIGCF_DEVICEINTERFACE: DWORD = 0x0000_0010;
const DIGCF_ALLCLASSES: DWORD = 0x0000_0004;
const SPDRP_HARDWAREID: DWORD = 0x0000_0001;
const SPDRP_SERVICE: DWORD = 0x0000_0004;

const PIPE_TRANSFER_TIMEOUT: ULONG = 0x03;
const ERROR_SEM_TIMEOUT: DWORD = 121;
const ERROR_DEVICE_NOT_CONNECTED: DWORD = 1167;
const ERROR_GEN_FAILURE: DWORD = 31;

/// Standard GUID_DEVINTERFACE_USB_DEVICE (`{A5DCBF10-6530-11D2-901F-00C04FB951ED}`).
#[repr(C)]
#[derive(Clone, Copy, Default)]
struct GUID {
    data1: u32,
    data2: u16,
    data3: u16,
    data4: [u8; 8],
}

const GUID_DEVINTERFACE_USB_DEVICE: GUID = GUID {
    data1: 0xA5DC_BF10,
    data2: 0x6530,
    data3: 0x11D2,
    data4: [0x90, 0x1F, 0x00, 0xC0, 0x4F, 0xB9, 0x51, 0xED],
};

#[repr(C)]
struct SP_DEVICE_INTERFACE_DATA {
    cb_size: DWORD,
    interface_class_guid: GUID,
    flags: DWORD,
    reserved: usize,
}

#[repr(C)]
struct SP_DEVINFO_DATA {
    cb_size: DWORD,
    class_guid: GUID,
    dev_inst: DWORD,
    reserved: usize,
}

#[repr(C)]
#[derive(Default)]
struct USB_INTERFACE_DESCRIPTOR {
    b_length: UCHAR,
    b_descriptor_type: UCHAR,
    b_interface_number: UCHAR,
    b_alternate_setting: UCHAR,
    b_num_endpoints: UCHAR,
    b_interface_class: UCHAR,
    b_interface_sub_class: UCHAR,
    b_interface_protocol: UCHAR,
    i_interface: UCHAR,
}

#[repr(C)]
#[derive(Default)]
struct WINUSB_PIPE_INFORMATION {
    pipe_type: u32,
    pipe_id: UCHAR,
    maximum_packet_size: USHORT,
    interval: UCHAR,
}

type FnWinUsbInitialize =
    unsafe extern "system" fn(HANDLE, *mut WINUSB_INTERFACE_HANDLE) -> BOOL;
type FnWinUsbFree = unsafe extern "system" fn(WINUSB_INTERFACE_HANDLE) -> BOOL;
type FnWinUsbQueryInterfaceSettings =
    unsafe extern "system" fn(WINUSB_INTERFACE_HANDLE, UCHAR, *mut USB_INTERFACE_DESCRIPTOR) -> BOOL;
type FnWinUsbQueryPipe = unsafe extern "system" fn(
    WINUSB_INTERFACE_HANDLE,
    UCHAR,
    UCHAR,
    *mut WINUSB_PIPE_INFORMATION,
) -> BOOL;
type FnWinUsbSetPipePolicy = unsafe extern "system" fn(
    WINUSB_INTERFACE_HANDLE,
    UCHAR,
    ULONG,
    ULONG,
    *const c_void,
) -> BOOL;
type FnWinUsbWritePipe = unsafe extern "system" fn(
    WINUSB_INTERFACE_HANDLE,
    UCHAR,
    *const u8,
    ULONG,
    *mut ULONG,
    *mut c_void,
) -> BOOL;
type FnWinUsbReadPipe = unsafe extern "system" fn(
    WINUSB_INTERFACE_HANDLE,
    UCHAR,
    *mut u8,
    ULONG,
    *mut ULONG,
    *mut c_void,
) -> BOOL;

#[link(name = "setupapi")]
extern "system" {
    fn SetupDiGetClassDevsW(
        class_guid: *const GUID,
        enumerator: *const u16,
        hwnd_parent: HANDLE,
        flags: DWORD,
    ) -> HDEVINFO;
    fn SetupDiEnumDeviceInterfaces(
        device_info_set: HDEVINFO,
        device_info_data: *mut c_void,
        interface_class_guid: *const GUID,
        member_index: DWORD,
        device_interface_data: *mut SP_DEVICE_INTERFACE_DATA,
    ) -> BOOL;
    fn SetupDiGetDeviceInterfaceDetailW(
        device_info_set: HDEVINFO,
        device_interface_data: *mut SP_DEVICE_INTERFACE_DATA,
        device_interface_detail_data: *mut c_void,
        device_interface_detail_data_size: DWORD,
        required_size: *mut DWORD,
        device_info_data: *mut c_void,
    ) -> BOOL;
    fn SetupDiEnumDeviceInfo(
        device_info_set: HDEVINFO,
        member_index: DWORD,
        device_info_data: *mut SP_DEVINFO_DATA,
    ) -> BOOL;
    fn SetupDiGetDeviceRegistryPropertyW(
        device_info_set: HDEVINFO,
        device_info_data: *mut SP_DEVINFO_DATA,
        property: DWORD,
        property_reg_data_type: *mut DWORD,
        property_buffer: *mut u8,
        property_buffer_size: DWORD,
        required_size: *mut DWORD,
    ) -> BOOL;
    fn SetupDiDestroyDeviceInfoList(device_info_set: HDEVINFO) -> BOOL;
}

#[link(name = "kernel32")]
extern "system" {
    fn LoadLibraryW(lib_file_name: *const u16) -> HMODULE;
    fn FreeLibrary(h_lib_module: HMODULE) -> BOOL;
    fn GetProcAddress(h_module: HMODULE, lp_proc_name: *const u8) -> *const c_void;
    fn CreateFileW(
        file_name: *const u16,
        desired_access: DWORD,
        share_mode: DWORD,
        security_attributes: *mut c_void,
        creation_disposition: DWORD,
        flags_and_attributes: DWORD,
        template_file: HANDLE,
    ) -> HANDLE;
    fn CloseHandle(h_object: HANDLE) -> BOOL;
    fn GetLastError() -> DWORD;
}

/// Diagnostic report for a connected Xbox 360 or Xbox One USB base.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct XboxUsbDiagnostic {
    pub family: BaseFamily,
    pub vid: u16,
    pub pid: u16,
    pub service_name: String,
    pub winusb_ready: bool,
}

fn wide_slice_to_string(buf: &[u16]) -> String {
    let end = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
    String::from_utf16_lossy(&buf[..end])
}

/// Scan Windows PnP USB devices for known Xbox 360 / Xbox One VID:PID pairs and check
/// whether `WinUSB` is bound as their driver service.
pub fn scan_xbox_usb_diagnostics(targets: &[(BaseFamily, u16, u16)]) -> Vec<XboxUsbDiagnostic> {
    let mut out = Vec::new();
    let usb_enum: Vec<u16> = "USB\0".encode_utf16().collect();

    unsafe {
        let dev_info = SetupDiGetClassDevsW(
            ptr::null(),
            usb_enum.as_ptr(),
            ptr::null_mut(),
            DIGCF_PRESENT | DIGCF_ALLCLASSES,
        );
        if dev_info == INVALID_HANDLE_VALUE || dev_info.is_null() {
            return out;
        }

        let mut idx: DWORD = 0;
        loop {
            let mut dev_data = SP_DEVINFO_DATA {
                cb_size: std::mem::size_of::<SP_DEVINFO_DATA>() as DWORD,
                class_guid: GUID::default(),
                dev_inst: 0,
                reserved: 0,
            };
            if SetupDiEnumDeviceInfo(dev_info, idx, &mut dev_data) == 0 {
                break;
            }
            idx += 1;

            let mut hwid_buf = [0u16; 512];
            if SetupDiGetDeviceRegistryPropertyW(
                dev_info,
                &mut dev_data,
                SPDRP_HARDWAREID,
                ptr::null_mut(),
                hwid_buf.as_mut_ptr() as *mut u8,
                (hwid_buf.len() * 2) as DWORD,
                ptr::null_mut(),
            ) == 0
            {
                continue;
            }
            let hwid = wide_slice_to_string(&hwid_buf).to_ascii_uppercase();

            for &(family, vid, pid) in targets {
                let needle = format!("VID_{vid:04X}&PID_{pid:04X}");
                if hwid.contains(&needle) {
                    let mut svc_buf = [0u16; 128];
                    let service_name = if SetupDiGetDeviceRegistryPropertyW(
                        dev_info,
                        &mut dev_data,
                        SPDRP_SERVICE,
                        ptr::null_mut(),
                        svc_buf.as_mut_ptr() as *mut u8,
                        (svc_buf.len() * 2) as DWORD,
                        ptr::null_mut(),
                    ) != 0
                    {
                        wide_slice_to_string(&svc_buf)
                    } else {
                        "None".to_string()
                    };

                    let winusb_ready = service_name.eq_ignore_ascii_case("WINUSB");
                    out.push(XboxUsbDiagnostic {
                        family,
                        vid,
                        pid,
                        service_name,
                        winusb_ready,
                    });
                    break;
                }
            }
        }
        SetupDiDestroyDeviceInfoList(dev_info);
    }

    out
}

/// Find the Win32 USB device interface path matching any `(vid, pid)` in `vid_pids`.
pub fn find_usb_interface_path(vid_pids: &[(u16, u16)]) -> Option<(u16, u16, String)> {
    unsafe {
        let dev_info = SetupDiGetClassDevsW(
            &GUID_DEVINTERFACE_USB_DEVICE,
            ptr::null(),
            ptr::null_mut(),
            DIGCF_PRESENT | DIGCF_DEVICEINTERFACE,
        );
        if dev_info == INVALID_HANDLE_VALUE || dev_info.is_null() {
            return None;
        }

        let mut index: DWORD = 0;
        let mut found = None;
        loop {
            let mut if_data = SP_DEVICE_INTERFACE_DATA {
                cb_size: std::mem::size_of::<SP_DEVICE_INTERFACE_DATA>() as DWORD,
                interface_class_guid: GUID::default(),
                flags: 0,
                reserved: 0,
            };
            if SetupDiEnumDeviceInterfaces(
                dev_info,
                ptr::null_mut(),
                &GUID_DEVINTERFACE_USB_DEVICE,
                index,
                &mut if_data,
            ) == 0
            {
                break;
            }
            index += 1;

            let mut required: DWORD = 0;
            SetupDiGetDeviceInterfaceDetailW(
                dev_info,
                &mut if_data,
                ptr::null_mut(),
                0,
                &mut required,
                ptr::null_mut(),
            );
            if required < 8 {
                continue;
            }

            let mut detail = vec![0u8; required as usize];
            let cb_size: DWORD = if cfg!(target_pointer_width = "64") { 8 } else { 6 };
            detail[0..4].copy_from_slice(&cb_size.to_ne_bytes());

            if SetupDiGetDeviceInterfaceDetailW(
                dev_info,
                &mut if_data,
                detail.as_mut_ptr() as *mut c_void,
                required,
                ptr::null_mut(),
                ptr::null_mut(),
            ) == 0
            {
                continue;
            }

            let path_wide: Vec<u16> = detail[4..]
                .chunks_exact(2)
                .map(|c| u16::from_ne_bytes([c[0], c[1]]))
                .collect();
            let path = wide_slice_to_string(&path_wide);
            let upper = path.to_ascii_uppercase();

            for &(vid, pid) in vid_pids {
                let needle = format!("VID_{vid:04X}&PID_{pid:04X}");
                if upper.contains(&needle) {
                    found = Some((vid, pid, path));
                    break;
                }
            }
            if found.is_some() {
                break;
            }
        }

        SetupDiDestroyDeviceInfoList(dev_info);
        found
    }
}

/// Active WinUSB handle with resolved Interrupt/Bulk IN & OUT pipe IDs.
pub struct WinUsbDevice {
    dll: HMODULE,
    file_handle: HANDLE,
    usb_handle: WINUSB_INTERFACE_HANDLE,
    pipe_in: u8,
    pipe_out: u8,
    fn_free: FnWinUsbFree,
    fn_set_policy: FnWinUsbSetPipePolicy,
    fn_write: FnWinUsbWritePipe,
    fn_read: FnWinUsbReadPipe,
    pub vid: u16,
    pub pid: u16,
}

unsafe impl Send for WinUsbDevice {}

impl WinUsbDevice {
    pub fn open(vid: u16, pid: u16, path: &str) -> Result<Self, TransportError> {
        let dll_name: Vec<u16> = "winusb.dll\0".encode_utf16().collect();
        let mut path_wide: Vec<u16> = path.encode_utf16().collect();
        path_wide.push(0);

        unsafe {
            let dll = LoadLibraryW(dll_name.as_ptr());
            if dll.is_null() {
                return Err(TransportError::Io(
                    "winusb.dll not available on this Windows system".to_string(),
                ));
            }

            macro_rules! load_fn {
                ($name:literal, $ty:ty) => {{
                    let p = GetProcAddress(dll, concat!($name, "\0").as_ptr());
                    if p.is_null() {
                        FreeLibrary(dll);
                        return Err(TransportError::Io(format!(
                            "Missing export {} in winusb.dll",
                            $name
                        )));
                    }
                    std::mem::transmute::<*const c_void, $ty>(p)
                }};
            }

            let fn_init = load_fn!("WinUsb_Initialize", FnWinUsbInitialize);
            let fn_free = load_fn!("WinUsb_Free", FnWinUsbFree);
            let fn_query_if = load_fn!("WinUsb_QueryInterfaceSettings", FnWinUsbQueryInterfaceSettings);
            let fn_query_pipe = load_fn!("WinUsb_QueryPipe", FnWinUsbQueryPipe);
            let fn_set_policy = load_fn!("WinUsb_SetPipePolicy", FnWinUsbSetPipePolicy);
            let fn_write = load_fn!("WinUsb_WritePipe", FnWinUsbWritePipe);
            let fn_read = load_fn!("WinUsb_ReadPipe", FnWinUsbReadPipe);

            let file_handle = CreateFileW(
                path_wide.as_ptr(),
                GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                ptr::null_mut(),
                OPEN_EXISTING,
                FILE_FLAG_OVERLAPPED,
                ptr::null_mut(),
            );
            if file_handle == INVALID_HANDLE_VALUE {
                let err = GetLastError();
                FreeLibrary(dll);
                return Err(TransportError::Io(format!(
                    "CreateFileW failed for WinUSB device 0x{vid:04X}:0x{pid:04X} (Win32 error {err}; ensure WinUSB driver is bound via Zadig)"
                )));
            }

            let mut usb_handle: WINUSB_INTERFACE_HANDLE = ptr::null_mut();
            if fn_init(file_handle, &mut usb_handle) == 0 {
                let err = GetLastError();
                CloseHandle(file_handle);
                FreeLibrary(dll);
                return Err(TransportError::Io(format!(
                    "WinUsb_Initialize failed (Win32 error {err}; bind WinUSB via Zadig)"
                )));
            }

            let mut if_desc = USB_INTERFACE_DESCRIPTOR::default();
            let mut pipe_in = 0u8;
            let mut pipe_out = 0u8;
            if fn_query_if(usb_handle, 0, &mut if_desc) != 0 {
                for ep in 0..if_desc.b_num_endpoints {
                    let mut pi = WINUSB_PIPE_INFORMATION::default();
                    if fn_query_pipe(usb_handle, 0, ep, &mut pi) != 0 {
                        if (pi.pipe_id & 0x80) != 0 && pipe_in == 0 {
                            pipe_in = pi.pipe_id;
                        } else if (pi.pipe_id & 0x80) == 0 && pipe_out == 0 {
                            pipe_out = pi.pipe_id;
                        }
                    }
                }
            }

            if pipe_in == 0 || pipe_out == 0 {
                fn_free(usb_handle);
                CloseHandle(file_handle);
                FreeLibrary(dll);
                return Err(TransportError::Io(format!(
                    "Could not find IN/OUT endpoints on WinUSB device 0x{vid:04X}:0x{pid:04X}"
                )));
            }

            // Default write timeout = 1000 ms
            let write_to: ULONG = 1000;
            fn_set_policy(
                usb_handle,
                pipe_out,
                PIPE_TRANSFER_TIMEOUT,
                std::mem::size_of::<ULONG>() as ULONG,
                &write_to as *const ULONG as *const c_void,
            );

            Ok(Self {
                dll,
                file_handle,
                usb_handle,
                pipe_in,
                pipe_out,
                fn_free,
                fn_set_policy,
                fn_write,
                fn_read,
                vid,
                pid,
            })
        }
    }

    pub fn write_raw(&mut self, data: &[u8]) -> Result<(), TransportError> {
        unsafe {
            let mut written: ULONG = 0;
            let ok = (self.fn_write)(
                self.usb_handle,
                self.pipe_out,
                data.as_ptr(),
                data.len() as ULONG,
                &mut written,
                ptr::null_mut(),
            );
            if ok != 0 {
                return Ok(());
            }
            let err = GetLastError();
            match err {
                ERROR_SEM_TIMEOUT => Err(TransportError::Timeout),
                ERROR_DEVICE_NOT_CONNECTED | ERROR_GEN_FAILURE => Err(TransportError::Disconnected),
                _ => Err(TransportError::Io(format!(
                    "WinUsb_WritePipe failed (Win32 error {err})"
                ))),
            }
        }
    }

    pub fn read_raw(&mut self, buf: &mut [u8], timeout: Duration) -> Result<usize, TransportError> {
        unsafe {
            let to_ms: ULONG = timeout.as_millis().clamp(1, u32::MAX as u128) as ULONG;
            (self.fn_set_policy)(
                self.usb_handle,
                self.pipe_in,
                PIPE_TRANSFER_TIMEOUT,
                std::mem::size_of::<ULONG>() as ULONG,
                &to_ms as *const ULONG as *const c_void,
            );

            let mut read_len: ULONG = 0;
            let ok = (self.fn_read)(
                self.usb_handle,
                self.pipe_in,
                buf.as_mut_ptr(),
                buf.len() as ULONG,
                &mut read_len,
                ptr::null_mut(),
            );
            if ok != 0 {
                return Ok(read_len as usize);
            }
            let err = GetLastError();
            match err {
                ERROR_SEM_TIMEOUT => Err(TransportError::Timeout),
                ERROR_DEVICE_NOT_CONNECTED | ERROR_GEN_FAILURE => Err(TransportError::Disconnected),
                _ => Err(TransportError::Io(format!(
                    "WinUsb_ReadPipe failed (Win32 error {err})"
                ))),
            }
        }
    }
}

impl Drop for WinUsbDevice {
    fn drop(&mut self) {
        unsafe {
            (self.fn_free)(self.usb_handle);
            CloseHandle(self.file_handle);
            FreeLibrary(self.dll);
        }
    }
}
