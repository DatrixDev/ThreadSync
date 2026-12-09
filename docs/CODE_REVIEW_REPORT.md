# B?o c?o r? so?t ThreadSync

| M?c ?? | File v? l?i | Kh?c ph?c v? x?c minh |
|---|---|---|
| Critical | thread_pool.c, nhi?u caller shutdown c?ng join worker | Tu?n t? h?a shutdown, ??i producer ?ang submit. Regression test concurrent shutdown |
| Critical | deadlock.c, watchdog ho?c worker t?o th?t b?i | Ph? barrier, join thread ?? t?o, tr? l?i. Test failure injection |
| High | deadlock.c, waitpid EINTR v? child th?t b?i | Retry waitpid v? x?c nh?n t?n hi?u ch?. Nh?nh POSIX ch?a ???c ch?y |
| High | workloads.c, FIFO kh?ng c? writer l?m worker treo | POSIX open nonblocking v? ki?m tra regular file. Test FIFO c?n NetBSD |
| High | benchmark.c, m?u ch?a kh?i t?o khi t?o worker th?t b?i | Truy?n l?i v? ch? so s?nh k?t qu? h?p l?. Failure injection v? static analysis |
| High | runtime.c, c? t?n hi?u chia s? gi?a c?c thread | Atomic lock-free. Build v? unit test |
| Medium | producer_consumer.c, r? semaphore khi kh?i t?o th?t b?i | Cleanup semaphore ??u ti?n. Test producer?consumer |
| Medium | task_shell.c, d?ng script d?i b? chia th?nh nhi?u l?nh | T? ch?i c? d?ng. test_application |
| Medium | thread_manager.c, parallel_compute.c, sysinfo.c | S?a cleanup v? ki?m tra overflow, l?i mutex attributes. Unit test |
| Medium | Makefile v? script thi?u ho?c thi?u timeout | B? sung build v? timeout. GNU make, test v? stress Windows |

Windows MinGW GCC 16.1 build release, debug, CLI v? test th?nh c?ng. Unit test c? 197 PASS, 0 FAIL, 3 SKIP. Test runner c? 33 PASS, 0 FAIL, 1 SKIP, bao g?m c?c ch??ng tr?nh unit v? CLI. Stress ch?y 10 v?ng th?nh c?ng. Xem tests/test_results.log.

Clang Static Analyzer c?n c?nh b?o chia cho capacity trong producer?consumer. Capacity ???c validate d??ng tr??c khi kh?i t?o queue. Sanitizer v? Valgrind ch?a ch?y.

Ch?a ki?m th? NetBSD 10.1, GCC 10.5, BSD make, libcurses, TUI t??ng t?c, fork/exec/poll/waitpid v? FIFO. Ch? ?? unsafe c? undefined behavior v? v?n ch?y trong ti?n tr?nh ch?nh, c?n c?ch ly process. pool_destroy y?u c?u owner ??i m?i caller, taskmgr_drain v? destroy c?n tu?n t? h?a. File I/O c? th? k?o d?i shutdown. Kh?ng th? kh?ng ??nh ?? lo?i b? m?i race v? starvation.

L?nh tr?n NetBSD

```sh
sh scripts/check_netbsd_env.sh
make clean
make
make cli
make debug
make test
sh examples/stress_test.sh 10
./threadsync run deadlock --strategy process --hold_ms 50 --watchdog_ms 500
./threadsync
```

Ki?m tra TUI b?ng terminal th?t v? ??i k?ch th??c trong l?c ch?y.

## Thời hạn của biến điều kiện trên NetBSD 10.1

Máy ảo amd64 báo 31 đạt, 3 lỗi. Phép thử hệ thống ghi nhận một lần gọi pthread trả `ETIMEDOUT` sau 19,7 ms cho thời hạn 30 ms. Mô-đun 6 và chương trình unit tổng hợp cũng thoát với mã 1. Log chi tiết hiện có trong workspace thuộc Windows. Chưa có dòng assertion của lần unit thất bại trên NetBSD để kết luận phép thử con nào gây lỗi.

`ts_deadline_after` cộng khoảng chờ vào đồng hồ được truyền vào và chuẩn hóa phần nano giây. `ts_cond_init_clock` chọn đồng hồ theo kết quả thực tế của `pthread_condattr_setclock`. Khi lời gọi thành công, biến điều kiện và thời hạn đều dùng MONOTONIC. Khi không đặt được thuộc tính, cả hai dùng REALTIME. Giá trị macro POSIX được in để tham khảo.

Trước khi sửa, trình chờ dùng ngay mã hết hạn từ pthread. Nay `ts_cond_wait_until` đọc lại chính đồng hồ của biến điều kiện khi nhận mã này. Nếu còn sớm, hàm trả quyền điều khiển cùng mutex cho vòng kiểm tra điều kiện. Nếu điều kiện còn sai, luồng chờ tiếp đến thời hạn cũ. Điều này cũng xử lý trường hợp bên khác báo hiệu trong lúc luồng đang lấy lại mutex. Nhóm luồng dùng cùng quy tắc. Barrier và bộ quản lý tác vụ đã có thời hạn tổng bên ngoài vòng lặp.

Mô-đun 6 bắt tay qua biến điều kiện để bên phát biết luồng thứ hai đã vào chờ. Nó ghi thời điểm phát tín hiệu khi giữ mutex, tránh nhầm thời gian được scheduler cấp CPU trở lại với thời gian phát tín hiệu. Ca hết hạn yêu cầu đủ toàn bộ thời gian đã cấu hình. Phép thử sysinfo hiển thị cả lần trả về đầu tiên của pthread và thời gian chờ cuối cùng của ứng dụng. Ca kiểm thử hồi quy đối chiếu thời điểm kết thúc với deadline trên đồng hồ mặc định và đồng hồ do runtime chọn.

Trong VM, `sysctl kern.clockrate` cho biết tần số tick. `./threadsync sysinfo` đo độ phân giải đồng hồ và hành vi chờ. Một mẫu 19,7 ms chưa xác định được ảnh hưởng riêng của kernel, bộ định thời ảo hoặc scheduler. Đối chiếu [NetBSD hz(9)](https://man.netbsd.org/hz.9) và [clock_getres(2)](https://man.netbsd.org/clock_getres.2).

Đã build và chạy bộ kiểm thử trên Windows/MSYS2: 33 đạt, 0 lỗi, 1 bỏ qua (chế độ tiến trình cần fork). Khi xác minh trên NetBSD, lưu log cũ trước khi chạy `make test`, vì script tạo lại `tests/test_results.log`. Cần kết quả của bản sửa trên VM để xác nhận đủ 34 phép thử.
