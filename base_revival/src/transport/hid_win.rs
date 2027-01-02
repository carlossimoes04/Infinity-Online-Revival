//! Native Windows USB HID backend for Universal Disney Infinity Bases
//! (PS3 / PS4 / Wii / Wii U — VID 0x0E6F, PID 0x0129).
//!
//! Uses standard Windows `hid.dll`, `setupapi.dll`, and `kernel32.dll` directly
//! (zero external crates, zero Zadig/custom drivers required).

use std::ffi::c_void;
use std::ptr;
use std::time::Duration;

use crate::protocol::PACKET_SIZE;
use crate::transport::{
    BaseFamily, BaseTransport, DetectedBase, TransportError, UNIVERSAL_HID_PID, UNIVERSAL_HID_VID,
};

type HANDLE = *mut c_void;
type HDEVINFO = *mut c_void;
type BOOL = i32;
type DWORD = u32;

const INVALID_HANDLE_VALUE: HANDLE = -1isize as HANDLE;
const GENERIC_READ: DWORD = 0x8000_0000;
const GENERIC_WRITE: DWORD = 0x4000_0000;
const FILE_SHARE_READ: DWORD = 0x0000_0001;
const FILE_SHARE_WRITE: DWORD = 0x0000_0002;
const OPEN_EXISTING: DWORD = 3;
const FILE_FLAG_OVERLAPPED: DWORD = 0x4000_0000;

const DIGCF_PRESENT: DWORD = 0x0000_0002;
const DIGCF_DEVICEINTERFACE: DWORD = 0x0000_0010;

const ERROR_IO_PENDING: DWORD = 997;
const ERROR_DEVICE_NOT_CONNECTED: DWORD = 1167;
const WAIT_OBJECT_0: DWORD = 0x0000_0000;
const WAIT_TIMEOUT: DWORD = 0x0000_0102;

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct GUID {
    data1: u32,
    data2: u16,
    data3: u16,
    data4: [u8; 8],
}

#[repr(C)]
struct SP_DEVICE_INTERFACE_DATA {
    cb_size: DWORD,
    interface_class_guid: GUID,
    flags: DWORD,
    reserved: usize,
}

#[repr(C)]
struct HIDD_ATTRIBUTES {
    size: DWORD,
    vendor_id: u16,
    product_id: u16,
    version_number: u16,
}

#[repr(C)]
struct OVERLAPPED {
    internal: usize,
    internal_high: usize,
    offset: DWORD,
    offset_high: DWORD,
    h_event: HANDLE,
}

#[link(name = "hid")]
extern "system" {
    fn HidD_GetHidGuid(hid_guid: *mut GUID);
    fn HidD_GetAttributes(hid_device_object: HANDLE, attributes: *mut HIDD_ATTRIBUTES) -> BOOL;
    fn HidD_GetProductString(
        hid_device_object: HANDLE,
        buffer: *mut c_void,
        buffer_length: DWORD,
    ) -> BOOL;
}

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
    fn SetupDiDestroyDeviceInfoList(device_info_set: HDEVINFO) -> BOOL;
}

#[link(name = "kernel32")]
extern "system" {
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
    fn CreateEventW(
        event_attributes: *mut c_void,
        manual_reset: BOOL,
        initial_state: BOOL,
        name: *const u16,
    ) -> HANDLE;
    fn ResetEvent(h_event: HANDLE) -> BOOL;
    fn WaitForSingleObject(h_handle: HANDLE, dw_milliseconds: DWORD) -> DWORD;
    fn ReadFile(
        h_file: HANDLE,
        lp_buffer: *mut c_void,
        n_number_of_bytes_to_read: DWORD,
        lp_number_of_bytes_read: *mut DWORD,
        lp_overlapped: *mut c_void,
    ) -> BOOL;
    fn WriteFile(
        h_file: HANDLE,
        lp_buffer: *const c_void,
        n_number_of_bytes_to_write: DWORD,
        lp_number_of_bytes_written: *mut DWORD,
        lp_overlapped: *mut c_void,
    ) -> BOOL;
    fn GetOverlappedResult(
        h_file: HANDLE,
        lp_overlapped: *mut OVERLAPPED,
        lp_number_of_bytes_transferred: *mut DWORD,
        b_wait: BOOL,
    ) -> BOOL;
    fn CancelIoEx(h_file: HANDLE, lp_overlapped: *mut OVERLAPPED) -> BOOL;
    fn GetLastError() -> DWORD;
}

fn wide_to_string(buf: &[u16]) -> String {
    let end = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
    String::from_utf16_lossy(&buf[..end])
}

/// Enumerate all connected Universal Disney Infinity Bases (`0x0E6F:0x0129`).
pub fn enumerate_universal_bases() -> Vec<DetectedBase> {
    let mut results = Vec::new();
    unsafe {
        let mut hid_guid = GUID::default();
        HidD_GetHidGuid(&mut hid_guid);

        let dev_info = SetupDiGetClassDevsW(
            &hid_guid,
            ptr::null(),
            ptr::null_mut(),
            DIGCF_PRESENT | DIGCF_DEVICEINTERFACE,
        );
        if dev_info == INVALID_HANDLE_VALUE || dev_info.is_null() {
            return results;
        }

        let mut index: DWORD = 0;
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
                &hid_guid,
                index,
                &mut if_data,
            ) == 0
            {
                break;
            }
            index += 1;

            let mut required_size: DWORD = 0;
            SetupDiGetDeviceInterfaceDetailW(
                dev_info,
                &mut if_data,
                ptr::null_mut(),
                0,
                &mut required_size,
                ptr::null_mut(),
            );
            if required_size < 8 {
                continue;
            }

            let mut detail_buf = vec![0u8; required_size as usize];
            // On x64 Windows, SP_DEVICE_INTERFACE_DETAIL_DATA_W.cbSize is 8; on x86 it is 6.
            let cb_size: DWORD = if cfg!(target_pointer_width = "64") { 8 } else { 6 };
            detail_buf[0..4].copy_from_slice(&cb_size.to_ne_bytes());

            if SetupDiGetDeviceInterfaceDetailW(
                dev_info,
                &mut if_data,
                detail_buf.as_mut_ptr() as *mut c_void,
                required_size,
                ptr::null_mut(),
                ptr::null_mut(),
            ) == 0
            {
                continue;
            }

            // DevicePath starts at byte offset 4 (UTF-16LE null-terminated).
            let path_bytes = &detail_buf[4..];
            let mut path_wide: Vec<u16> = path_bytes
                .chunks_exact(2)
                .map(|c| u16::from_ne_bytes([c[0], c[1]]))
                .collect();
            if path_wide.last() != Some(&0) {
                path_wide.push(0);
            }

            // Open with minimal access first just to query VID/PID.
            let h = CreateFileW(
                path_wide.as_ptr(),
                0,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                ptr::null_mut(),
                OPEN_EXISTING,
                0,
                ptr::null_mut(),
            );
            if h == INVALID_HANDLE_VALUE {
                continue;
            }

            let mut attrs = HIDD_ATTRIBUTES {
                size: std::mem::size_of::<HIDD_ATTRIBUTES>() as DWORD,
                vendor_id: 0,
                product_id: 0,
                version_number: 0,
            };
            let ok = HidD_GetAttributes(h, &mut attrs) != 0;
            if ok && attrs.vendor_id == UNIVERSAL_HID_VID && attrs.product_id == UNIVERSAL_HID_PID {
                let mut prod_wide = [0u16; 128];
                let product_name = if HidD_GetProductString(
                    h,
                    prod_wide.as_mut_ptr() as *mut c_void,
                    (prod_wide.len() * 2) as DWORD,
                ) != 0
                {
                    wide_to_string(&prod_wide)
                } else {
                    "Disney Infinity Base".to_string()
                };

                results.push(DetectedBase {
                    family: BaseFamily::UniversalHid,
                    vid: attrs.vendor_id,
                    pid: attrs.product_id,
                    path: wide_to_string(&path_wide),
                    product_name,
                });
            }
            CloseHandle(h);
        }

        SetupDiDestroyDeviceInfoList(dev_info);
    }
    results
}

/// Active Windows USB HID transport for a Universal Disney Infinity Base.
pub struct WinHidTransport {
    handle: HANDLE,
    read_event: HANDLE,
    write_event: HANDLE,
    read_ov: Box<OVERLAPPED>,
    read_buf: Box<[u8; PACKET_SIZE + 1]>,
    read_pending: bool,
    info: DetectedBase,
}

unsafe impl Send for WinHidTransport {}

impl WinHidTransport {
    /// Open the first connected Universal Disney Infinity Base (`0x0E6F:0x0129`).
    pub fn open_first() -> Result<Self, TransportError> {
        let bases = enumerate_universal_bases();
        let first = bases.into_iter().next().ok_or_else(|| {
            TransportError::NotFound(format!(
                "No Universal USB HID Disney Infinity Base (VID 0x{UNIVERSAL_HID_VID:04X}, PID 0x{UNIVERSAL_HID_PID:04X}) detected."
            ))
        })?;
        Self::open_detected(first)
    }

    pub fn open_detected(info: DetectedBase) -> Result<Self, TransportError> {
        let mut path_wide: Vec<u16> = info.path.encode_utf16().collect();
        path_wide.push(0);

        unsafe {
            let handle = CreateFileW(
                path_wide.as_ptr(),
                GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                ptr::null_mut(),
                OPEN_EXISTING,
                FILE_FLAG_OVERLAPPED,
                ptr::null_mut(),
            );
            if handle == INVALID_HANDLE_VALUE {
                let err = GetLastError();
                return Err(TransportError::Io(format!(
                    "CreateFileW failed for '{}' (Win32 error {err})",
                    info.path
                )));
            }

            let read_event = CreateEventW(ptr::null_mut(), 1, 0, ptr::null());
            let write_event = CreateEventW(ptr::null_mut(), 1, 0, ptr::null());
            if read_event.is_null() || write_event.is_null() {
                if !read_event.is_null() {
                    CloseHandle(read_event);
                }
                if !write_event.is_null() {
                    CloseHandle(write_event);
                }
                CloseHandle(handle);
                return Err(TransportError::Io("CreateEventW failed".to_string()));
            }

            let read_ov = Box::new(OVERLAPPED {
                internal: 0,
                internal_high: 0,
                offset: 0,
                offset_high: 0,
                h_event: read_event,
            });

            Ok(Self {
                handle,
                read_event,
                write_event,
                read_ov,
                read_buf: Box::new([0u8; PACKET_SIZE + 1]),
                read_pending: false,
                info,
            })
        }
    }

    fn extract_read_frame(&self, bytes_read: DWORD) -> [u8; PACKET_SIZE] {
        let mut out = [0u8; PACKET_SIZE];
        if bytes_read >= (PACKET_SIZE + 1) as DWORD {
            // Standard Windows HID report: byte 0 is Report ID (0x00), bytes 1..33 are payload.
            out.copy_from_slice(&self.read_buf[1..=PACKET_SIZE]);
        } else {
            let n = (bytes_read as usize).min(PACKET_SIZE);
            out[..n].copy_from_slice(&self.read_buf[..n]);
        }
        out
    }
}

impl BaseTransport for WinHidTransport {
    fn family(&self) -> BaseFamily {
        BaseFamily::UniversalHid
    }

    fn description(&self) -> String {
        format!(
            "{} [0x{:04X}:0x{:04X}]",
            self.info.product_name, self.info.vid, self.info.pid
        )
    }

    fn write_frame(&mut self, frame: &[u8; PACKET_SIZE]) -> Result<(), TransportError> {
        let mut report = [0u8; PACKET_SIZE + 1];
        report[0] = 0x00; // HID Report ID 0
        report[1..].copy_from_slice(frame);

        unsafe {
            ResetEvent(self.write_event);
            let mut ov = OVERLAPPED {
                internal: 0,
                internal_high: 0,
                offset: 0,
                offset_high: 0,
                h_event: self.write_event,
            };
            let mut written: DWORD = 0;
            let ok = WriteFile(
                self.handle,
                report.as_ptr() as *const c_void,
                report.len() as DWORD,
                &mut written,
                &mut ov as *mut OVERLAPPED as *mut c_void,
            );
            if ok != 0 {
                return Ok(());
            }

            let err = GetLastError();
            if err == ERROR_DEVICE_NOT_CONNECTED {
                return Err(TransportError::Disconnected);
            }
            if err != ERROR_IO_PENDING {
                return Err(TransportError::Io(format!(
                    "WriteFile failed (Win32 error {err})"
                )));
            }

            let wait = WaitForSingleObject(self.write_event, 1000);
            if wait == WAIT_OBJECT_0 {
                if GetOverlappedResult(self.handle, &mut ov, &mut written, 0) != 0 {
                    return Ok(());
                }
                let e = GetLastError();
                if e == ERROR_DEVICE_NOT_CONNECTED {
                    return Err(TransportError::Disconnected);
                }
                return Err(TransportError::Io(format!(
                    "WriteFile overlapped result failed (Win32 error {e})"
                )));
            }

            CancelIoEx(self.handle, &mut ov);
            let _ = GetOverlappedResult(self.handle, &mut ov, &mut written, 1);
            Err(TransportError::Timeout)
        }
    }

    fn read_frame(&mut self, timeout: Duration) -> Result<[u8; PACKET_SIZE], TransportError> {
        unsafe {
            let mut bytes_read: DWORD = 0;

            if !self.read_pending {
                ResetEvent(self.read_event);
                self.read_ov.internal = 0;
                self.read_ov.internal_high = 0;
                self.read_ov.offset = 0;
                self.read_ov.offset_high = 0;
                self.read_ov.h_event = self.read_event;

                let ok = ReadFile(
                    self.handle,
                    self.read_buf.as_mut_ptr() as *mut c_void,
                    self.read_buf.len() as DWORD,
                    &mut bytes_read,
                    &mut *self.read_ov as *mut OVERLAPPED as *mut c_void,
                );
                if ok != 0 {
                    return Ok(self.extract_read_frame(bytes_read));
                }

                let err = GetLastError();
                if err == ERROR_DEVICE_NOT_CONNECTED {
                    return Err(TransportError::Disconnected);
                }
                if err != ERROR_IO_PENDING {
                    return Err(TransportError::Io(format!(
                        "ReadFile failed (Win32 error {err})"
                    )));
                }
                self.read_pending = true;
            }

            let wait_ms = timeout.as_millis().min(u32::MAX as u128) as DWORD;
            let wait = WaitForSingleObject(self.read_event, wait_ms);
            match wait {
                WAIT_OBJECT_0 => {
                    self.read_pending = false;
                    if GetOverlappedResult(self.handle, &mut *self.read_ov, &mut bytes_read, 0) != 0
                    {
                        Ok(self.extract_read_frame(bytes_read))
                    } else {
                        let e = GetLastError();
                        if e == ERROR_DEVICE_NOT_CONNECTED {
                            Err(TransportError::Disconnected)
                        } else {
                            Err(TransportError::Io(format!(
                                "ReadFile overlapped result failed (Win32 error {e})"
                            )))
                        }
                    }
                }
                WAIT_TIMEOUT => {
                    // Keep `read_pending = true` so no in-flight HID interrupt packet is lost!
                    Err(TransportError::Timeout)
                }
                _ => {
                    self.read_pending = false;
                    Err(TransportError::Io(format!(
                        "WaitForSingleObject failed (code {wait})"
                    )))
                }
            }
        }
    }
}

impl Drop for WinHidTransport {
    fn drop(&mut self) {
        unsafe {
            if self.read_pending {
                CancelIoEx(self.handle, &mut *self.read_ov);
                let mut transferred: DWORD = 0;
                let _ = GetOverlappedResult(self.handle, &mut *self.read_ov, &mut transferred, 1);
                self.read_pending = false;
            }
            CloseHandle(self.read_event);
            CloseHandle(self.write_event);
            CloseHandle(self.handle);
        }
    }
}
