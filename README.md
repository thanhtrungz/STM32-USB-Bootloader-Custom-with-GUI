# STM32 Custom USB Bootloader & PyQt Host Tool

Một giải pháp Bootloader tùy chỉnh chạy trên **STM32F411 (Black Pill)** sử dụng giao thức **USB Full-Speed (HID/Bulk)** để cập nhật firmware từ máy tính thông qua giao diện người dùng build bằng **PyQt5**.

## 🏗 Project Overview
Project này mô phỏng lại cách hoạt động của STM32CubeProgrammer nhưng sử dụng một giao thức truyền nhận dữ liệu tự định nghĩa (Custom Protocol). Nó cho phép:
- Xóa các sector bộ nhớ Flash cụ thể.
- Ghi dữ liệu Firmware mới vào Flash.
- Nhảy (Jump) tới địa chỉ ứng dụng người dùng (Application) một cách an toàn.

## 🚀 Tính năng chính
- **Bare-metal USB Implementation**: Tận dụng HAL PCD (Peripheral Control Driver) để xử lý USB ở mức thấp.
- **Custom Protocol**: Sử dụng cấu trúc gói tin (Packet Framing) với SOF, Command, Payload và EOF để đảm bảo tính toàn vẹn dữ liệu.
- **Safety Jump**: Cơ chế State Machine đảm bảo thiết bị chỉ nhảy sang code ứng dụng sau khi đã phản hồi USB ACK thành công cho Host.
- **GUI Python**: Giao diện trực quan, hiển thị log quá trình nạp và trạng thái thiết bị.

## 🛠 Công nghệ sử dụng
- **Firmware**: C (STM32 HAL), STM32CubeIDE.
- **Host App**: Python 3, PySide6, PyUSB
- **Hardware**: STM32F411CEU6 (Kit STM32 Black Pill với cổng USB Type-C).

## 📟 Cấu trúc gói tin (Communication Protocol)
Mọi lệnh từ máy tính gửi xuống đều tuân theo định dạng:
`[SOF (0xA5)] [Command] [Length] [Payload (N bytes)] [EOF (0x55)]`

| Command | Giá trị | Ý nghĩa |
| :--- | :---: | :--- |
| CMD_ERASE | 0x01 | Xóa sector flash được chỉ định |
| CMD_WRITE | 0x02 | Ghi dữ liệu vào địa chỉ flash |
| CMD_JUMP  | 0x03 | Thoát Bootloader và chạy App chính |

## 📸 Demo & Screenshots
![Giao diện phần mềm trên PC](Docs/screenshot.png)

## 🛠 Cách cài đặt & Sử dụng
1. **Firmware**: Nạp file hex/bin trong thư mục `Firmware/` vào STM32.
2. **Host PC**:
   - Cài đặt thư viện: `pip install PySide6 pyusb`
   - Chạy ứng dụng: `python Host_PC/main.py`
3. **Thao tác**: Kết nối USB, chọn file Firmware cần nạp, nhập địa chỉ bắt đầu và nhấn 'Start Programming'.

## 📝 License
Distributed under the MIT License.