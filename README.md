# ThreadSync

Đồ án Lập trình hệ thống tại VKU, minh họa đa luồng và đồng bộ hóa bằng C11, POSIX Threads và curses trên NetBSD 10.1.

```sh
sh scripts/check_netbsd_env.sh
make
make test
sh examples/stress_test.sh 10
./threadsync
```

Giao diện dùng tiếng Việt có dấu. Trong terminal UTF-8, chạy `./threadsync`, dùng ↑/↓ để chọn, Enter để mở, `r` để chạy và `q` để quay lại. Có thể chạy `./threadsync help` để xem cú pháp dòng lệnh.

Các đích build gồm all, run, cli, debug, tests, test, benchmark, clean, distclean và help. Xem [hướng dẫn build](docs/BUILD_GUIDE.md), [hướng dẫn sử dụng](docs/USER_GUIDE.md) và [báo cáo rà soát](docs/CODE_REVIEW_REPORT.md).
