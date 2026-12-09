# ThreadSync – Tài liệu ôn tập và chuẩn bị bảo vệ (Tiếng Việt)

Đồ án: **Implementation and Visualization of Threading and Synchronization Mechanisms on NetBSD**
Môn Lập trình Hệ thống, VKU. Nhóm: Võ Quốc Đạt (24IT333), Nguyễn Kỳ Vỹ (24IT319), Nguyễn Phúc An (24IT002), Nguyễn Thành Đô (24IT335).

Tài liệu này giúp cả nhóm:
1. nắm lý thuyết;
2. biết lý thuyết nằm ở đâu trong mã nguồn;
3. chạy demo trơn tru khi bảo vệ;
4. trả lời các câu hỏi thường gặp.

Mỗi khái niệm đều kèm tên file và tên hàm để mở ra chỉ cho giảng viên xem.

> **Lưu ý trung thực:** chương trình được phát triển và kiểm thử trên Windows (MinGW-w64 GCC 15 + winpthreads) vì môi trường phát triển không có máy NetBSD. **Chưa build và chạy trên NetBSD.** Trước khi bảo vệ, nhóm phải chạy trên NetBSD 10.1 theo checklist ở mục 8 và sửa nếu có lỗi.

---

## 1. Kiến thức nền

### 1.1 Process và thread

| | Process (tiến trình) | Thread (luồng) |
|---|---|---|
| Không gian địa chỉ | riêng (copy-on-write sau `fork`) | **dùng chung** với các thread khác trong process |
| Tạo | `fork()` (+ `exec`) | `pthread_create()` |
| Giao tiếp | pipe, socket, shared memory... | biến dùng chung → **phải đồng bộ** |
| Chi phí tạo / chuyển ngữ cảnh | lớn hơn | nhỏ hơn |
| Lỗi một bên | thường không ảnh hưởng process khác | một thread làm hỏng bộ nhớ → cả process hỏng |

Module 1 chứng minh điều này bằng thực nghiệm (`src/demos/thread_manager.c`):
- thread ghi `999` vào biến chung, main thấy `999`;
- process con sau `fork()` ghi `999`, process cha vẫn thấy giá trị cũ;
- mọi thread đều in ra cùng một PID.

### 1.2 Vòng đời một thread POSIX

- `pthread_create(&t, attr, fn, arg)`: thread bắt đầu chạy `fn(arg)`.
- `pthread_join(t, &ret)`: chờ thread kết thúc và lấy giá trị trả về (`void *`). Một thread phải được join đúng **một lần**, nếu không sẽ rò rỉ tài nguyên (giống "zombie").
- `pthread_detach(t)`: thread tự giải phóng khi kết thúc và **không được join** nữa. Muốn biết nó xong lúc nào phải tự báo, ví dụ bằng mutex + condvar; module 1 dùng một "latch".
- Trạng thái hiển thị trong chương trình: NEW → RUNNING ⇄ WAITING / CRITICAL / SLEEPING → FINISHED → JOINED (hoặc ABORTED).

### 1.3 Race condition và critical section

- **Race condition:** kết quả phụ thuộc vào thứ tự xen kẽ của các thread.
- **Critical section:** đoạn mã truy cập dữ liệu chung mà tại một thời điểm chỉ được một thread thực hiện.

Ví dụ kinh điển `counter++` gồm 3 bước: đọc, cộng 1, ghi. Hai thread cùng đọc 5 rồi cùng ghi 6 thì **mất một lần cập nhật** (lost update).

**Điểm đặc biệt của đồ án:**
- Trong C11, data race trên biến thường là **undefined behaviour (UB)**: compiler được phép tối ưu tùy ý và kết quả không còn ý nghĩa.
- Vì vậy chế độ mặc định `loadstore` dùng `atomic_load` + `atomic_store` (`src/demos/race_condition.c`, khoảng dòng 118). Mỗi thao tác riêng lẻ là nguyên tử, nhưng **cặp** đọc–ghi thì không, nên vẫn mất cập nhật thật mà **không có UB**:

```c
long long v = atomic_load_explicit(w->shared_atomic, memory_order_relaxed);
if (yield_now) sched_yield();          /* nới rộng "cửa sổ" giữa đọc và ghi */
atomic_store_explicit(w->shared_atomic, v + 1, memory_order_relaxed);
```

- Cách sửa:
  - `mutex`: bọc cả đọc–sửa–ghi trong `pthread_mutex_lock/unlock`;
  - `atomic`: một thao tác `atomic_fetch_add` duy nhất (read-modify-write nguyên tử), hoặc vòng lặp CAS cho kịch bản kho hàng (kiểm tra rồi mới trừ).
- Data race thật (UB) chỉ nằm ở `src/demos/race_unsafe.c`, chạy với `--mode unsafe`, có cảnh báo rõ.

### 1.4 Mutex

- Mutex là khóa loại trừ lẫn nhau: chỉ thread đang giữ mới được mở khóa.
- API: `pthread_mutex_init/lock/trylock/timedlock/unlock/destroy`.
- Đồ án dùng kiểu `PTHREAD_MUTEX_ERRORCHECK`: khóa lại lần hai trả về `EDEADLK`, mở khóa khi không giữ trả về `EPERM`, thay vì UB. Module 13 kiểm tra trực tiếp `EDEADLK`.
- `trylock` không chờ: trả về `EBUSY` nếu khóa đang bận. Dùng để làm việc khác hoặc để tránh deadlock.
- Module 4 đo **occupancy**, tức số thread đồng thời trong critical section, bằng một biến atomic. Không khóa thì giá trị lớn hơn 1; có mutex thì luôn bằng 1.

### 1.5 Semaphore

- Semaphore là một bộ đếm không âm:
  - `sem_wait`: nếu bộ đếm > 0 thì giảm 1, nếu bằng 0 thì chờ;
  - `sem_post`: tăng 1 và đánh thức một thread đang chờ.
- **Counting semaphore** (giá trị N) giới hạn N thread dùng đồng thời một nhóm tài nguyên (module 5).
- **Binary semaphore** (giá trị 1) gần giống mutex, nhưng **không có chủ sở hữu**: thread nào cũng `post` được. Vì vậy semaphore hợp với việc *báo hiệu*, còn mutex hợp với việc *bảo vệ dữ liệu*.
- Đồ án dùng semaphore không tên `sem_init(&s, 0, N)`. Trên NetBSD cần link `-lrt`.

### 1.6 Condition variable

- Condition variable dùng để chờ đến khi một **điều kiện** (predicate) trên dữ liệu chung thành đúng. Nó luôn đi kèm một mutex.
- Mẫu bắt buộc:

```c
pthread_mutex_lock(&m);
while (!dieu_kien)                 /* WHILE, không phải IF */
    pthread_cond_wait(&cv, &m);    /* nhả m khi ngủ, lấy lại m khi thức */
/* ... dùng dữ liệu, điều kiện chắc chắn đúng ... */
pthread_mutex_unlock(&m);
```

- **Tại sao phải dùng `while`:**
  - *spurious wakeup*: thread có thể thức dậy mà không ai signal;
  - với `broadcast`, nhiều thread cùng thức nhưng chỉ một thread lấy được "vé", những thread còn lại phải ngủ tiếp.
- Module 6 cố tình broadcast nhiều lần khi điều kiện vẫn sai (false wakeup) và kiểm tra rằng lúc thoát vòng chờ điều kiện luôn đúng.
- `signal` đánh thức **một** thread, `broadcast` đánh thức **tất cả**.
- `pthread_cond_timedwait` nhận một **thời điểm tuyệt đối**. Đồ án đặt đồng hồ của condvar là `CLOCK_MONOTONIC` (`pthread_condattr_setclock`) để timeout không bị ảnh hưởng khi người dùng chỉnh giờ hệ thống. Xem `ts_cond_init_clock` trong `src/synchronization/sync_utils.c`.

### 1.7 Producer–Consumer (bounded buffer)

- Producer không được ghi khi buffer đầy, consumer không được đọc khi buffer rỗng.
- **Hai cách cài đặt** (`src/synchronization/producer_consumer.c`):
  1. mutex + 2 condvar (`not_full`, `not_empty`), chờ trong vòng `while (cq_is_full(...))` / `while (cq_is_empty(...) && !producers_done)`;
  2. semaphore `empty = N`, `full = 0` + mutex bảo vệ chỉ số head/tail. Thứ tự đúng là `sem_wait(empty)` **rồi mới** `lock(mutex)`; đảo ngược thứ tự này có thể gây deadlock.
- **Kết thúc an toàn:**
  - bản condvar: producer xong thì đặt cờ và broadcast;
  - bản semaphore: gửi "poison pill" cho từng consumer.
- **Kiểm chứng:** mảng `seen[]` atomic đánh dấu từng item, phải đủ và không trùng.

### 1.8 Reader–Writer

- Nhiều reader được đọc cùng lúc; writer cần độc quyền. API: `pthread_rwlock_rdlock/wrlock/tryrdlock/trywrlock/unlock`.
- Module 8 so sánh rwlock với mutex thường trên cùng một khối lượng công việc. Với rwlock, số reader đồng thời tối đa lớn hơn 1; với mutex luôn bằng 1. Mọi reader kiểm tra bất biến `records[i] == version` để phát hiện đọc dữ liệu đang ghi dở.
- **Không khẳng định fairness:** ưu tiên reader hay writer là do cài đặt libpthread của NetBSD. Chương trình chỉ đo thời gian chờ thực tế.

### 1.9 Deadlock

**Bốn điều kiện Coffman** (cần đủ cả 4 mới xảy ra deadlock):
1. Mutual exclusion (loại trừ lẫn nhau).
2. Hold and wait (giữ và chờ).
3. No preemption (không thu hồi cưỡng bức).
4. Circular wait (chờ vòng tròn).

Ba hướng xử lý:

| Hướng | Trong đồ án (`src/synchronization/deadlock.c`) | Phá điều kiện |
|---|---|---|
| **Phát hiện + khôi phục** | `detect`: watchdog dựng **wait-for graph** (cạnh Tᵢ → Tⱼ nghĩa là Tᵢ chờ tài nguyên Tⱼ đang giữ) 50 ms một lần, tìm chu trình bằng DFS (`dl_wfg_find_cycle`), xác nhận qua 2 lần quét, chọn nạn nhân, và nạn nhân **tự nhả khóa của mình** rồi thử lại | no preemption (một cách hợp tác) |
| **Phòng ngừa** | `ordering`: luôn khóa tài nguyên số nhỏ trước | circular wait |
| | `trylock`: lấy khóa thứ hai bằng `trylock`, thất bại thì nhả khóa thứ nhất và chờ ngẫu nhiên | hold and wait |
| | `timeout`: `pthread_mutex_timedlock`, hết giờ thì nhả và thử lại | hold and wait |
| **Minh họa deadlock thật** | `process`: deadlock thật trong **process con** (`fork` + `exec`). Cha đọc pipe bằng `poll()`; quá `watchdog_ms` thì `kill(SIGKILL)` + `waitpid` | – |

**Ràng buộc an toàn của đề bài và cách đáp ứng:**
- **Chương trình chính không bao giờ treo:** mọi lần chờ đều có timeout hoặc có thể bị phá vòng.
- **Không unlock mutex từ thread không sở hữu:** nạn nhân tự nhả khóa của mình.
- **Không dùng `pthread_cancel`:** dừng bằng cờ hợp tác (`ts_cancel_requested`), thread được join đầy đủ.
- **Deadlock không khôi phục được chỉ xảy ra trong process cách ly:** process con bị giết thì hệ điều hành thu hồi mọi tài nguyên của nó.

> **Tại sao phải `exec` sau `fork`?** Process cha có nhiều thread. Sau `fork`, process con chỉ còn một thread, và các mutex có thể đang bị thread khác "giữ" ở trạng thái không nhất quán. Vì thế giữa `fork` và `exec` chỉ được gọi hàm *async-signal-safe* (`dup2`, `close`, `execvp`, `_exit`). Chế độ ẩn `--internal-deadlock-child` được xử lý ngay đầu `main()`.

### 1.10 Thread pool

- **Vấn đề:** tạo một thread cho mỗi task tốn chi phí tạo/hủy và dễ tạo quá nhiều thread.
- **Giải pháp:** N worker cố định lấy task từ **hàng đợi có giới hạn** (`src/thread_pool/task_queue.c` + `thread_pool.c`). Đây chính là bài toán producer–consumer.
- Khi hàng đợi đầy:
  - `pool_submit(..., block=true)` chờ (*back-pressure*: người gửi bị chậm lại);
  - `block=false` trả về `EAGAIN`.
- **Shutdown:**
  - `GRACEFUL`: chạy hết task trong hàng đợi;
  - `IMMEDIATE`: hủy task chưa chạy, gọi callback `on_discard` để giải phóng tham số.

  Trong cả hai trường hợp, task đang chạy luôn được chạy xong và mọi worker được join **trước khi** giải phóng bộ nhớ.
- Benchmark (module 12, suite `pool`) đo thực tế: tạo thread cho mỗi task so với dùng pool.

### 1.11 Atomic và memory order (câu hỏi nâng cao)

- `<stdatomic.h>` (C11) có `atomic_int`, `atomic_fetch_add`, `atomic_compare_exchange_*`.
- Đồ án dùng `memory_order_relaxed` cho các bộ đếm thống kê, vì chỉ cần tính nguyên tử, không cần thứ tự với dữ liệu khác.
- Dữ liệu thật luôn được bảo vệ bằng mutex/rwlock. Mutex có ngữ nghĩa acquire/release nên đảm bảo thứ tự bộ nhớ.

### 1.12 Đo thời gian

- Dùng `clock_gettime(CLOCK_MONOTONIC)` (`ts_now_ns` trong `src/utils/platform.c`). Đồng hồ này không lùi khi chỉnh giờ hệ thống, nên phù hợp để đo khoảng thời gian.
- Benchmark chạy warm-up trước, sau đó lặp `runs` lần và báo cáo mean/min/max/stddev.
- **Speedup** = T(1 thread) / T(N thread); **efficiency** = speedup / N.
- Theo **định luật Amdahl**, phần tuần tự (tạo thread, gộp kết quả) giới hạn speedup.

---

## 2. Bản đồ mã nguồn

```
src/main.c                    điểm vào: tùy chọn toàn cục, chọn TUI / menu / lệnh CLI
src/core/modules.c            BẢNG 14 MODULE: tham số (min/max/mặc định), hàm chạy, hàm báo cáo
src/core/report.c             báo cáo + các dòng [PASS]/[FAIL]
src/core/logger.c             logger an toàn luồng (ring buffer 1024 + file logs/threadsync.log)
src/core/runtime.c            tín hiệu SIGINT/SIGTERM -> cờ sig_atomic_t; hủy hợp tác
src/monitor/monitor.c         nơi các thread "công bố" trạng thái; UI chỉ đọc snapshot
src/synchronization/sync_utils.c   wrapper lock/cond/sem có kiểm tra lỗi, gate, barrier có timeout
src/synchronization/lock_order.c   kiểm tra thứ tự khóa theo "rank" lúc chạy
src/demos/*                   module 1-3
src/synchronization/*         module 4-9
src/thread_pool/*             hàng đợi, pool, module 10
src/application/*             module 11 (task manager + shell lệnh)
src/benchmark/benchmark.c     module 12
src/monitor/sysinfo.c         module 13
src/ui/tui.c, src/ui/cli.c    giao diện curses và dòng lệnh
tests/*.c                     5 chương trình unit test, mỗi chương trình có watchdog
```

**Luồng đi khi chạy một module:**
1. `cli.c` (lệnh `run`) hoặc `tui.c` (thread *runner*) gọi `modules_execute()` trong `modules.c`.
2. Hàm đó gọi `xxx_validate`, sau đó `xxx_run` (tạo thread, đồng bộ, đo đạc, kiểm chứng), rồi `xxx_report` (in báo cáo và các dòng PASS/FAIL).
3. Trong lúc chạy, thread gọi `monitor_set_state()` và `LOG_INFO()`. UI thread lấy `monitor_snapshot()` 10 lần/giây và vẽ từ **bản sao**, không giữ khóa nào khi vẽ.

**Quy tắc quan trọng của TUI:** chỉ UI thread gọi curses. Lý do: curses **không thread-safe**. Worker không bao giờ chờ UI.

---

## 3. Module 11 – Concurrent Task Processing System

Đây là phần "ứng dụng thực tế" và hay được hỏi nhiều nhất. Xem sơ đồ trong [ARCHITECTURE.md](ARCHITECTURE.md), mục 5.

**Đường đi của một task:**
1. `taskmgr_submit()` kiểm tra tham số, cấp id và ghi bản ghi **PENDING** vào *registry* (bảo vệ bằng `pthread_rwlock`), rồi đẩy id vào *intake FIFO* (mutex + condvar).
2. **Dispatcher thread** lấy id, chuyển sang **QUEUED** và gọi `pool_submit(block=true)`. Nếu pool đầy thì dispatcher chờ: đây là back-pressure.
3. **Worker** lấy task và chuyển sang **RUNNING**. Task đọc file (`file`, `checksum`) phải qua **semaphore I/O** (`io_limit`), nên dù nhiều worker rảnh, số task đọc file đồng thời vẫn bị giới hạn.
4. Phần tính toán chạy **không giữ khóa nào**. Xong thì ghi kết quả và chuyển sang **COMPLETED** hoặc **FAILED** (ví dụ file không tồn tại, lỗi được lưu lại).
5. Cập nhật thống kê (mutex `stats_lock`) và broadcast `idle_cv` cho lệnh `wait`.

**Hủy task:** chỉ task PENDING/QUEUED mới hủy được (sang **CANCELLED**). Task RUNNING không bị ngắt giữa chừng. Đây là lựa chọn an toàn: không có trạng thái dở dang, không cần `pthread_cancel`.

**Thứ tự khóa:**
- registry (rank 10) → stats (rank 20);
- intake (rank 30) không bao giờ giữ cùng khóa khác.

`lock_order.c` đếm số lần vi phạm, và test yêu cầu con số này bằng 0. Đây là cách **phòng ngừa deadlock bằng thứ tự tài nguyên** áp dụng vào hệ thống thật.

**Tắt hệ thống (`taskmgr_drain`):**
1. ngừng nhận task;
2. chờ hết task (Ctrl+C thì hủy task chưa chạy);
3. đóng intake và join dispatcher;
4. shutdown pool graceful và join các worker;
5. sau cùng mới giải phóng bộ nhớ.

**Tại sao dùng rwlock cho registry:** `list`, `show`, `stats` và giao diện đọc rất thường xuyên, còn chuyển trạng thái chỉ là các lần ghi ngắn.

---

## 4. Kịch bản demo khi bảo vệ (khoảng 15 phút)

Chuẩn bị:
- terminal NetBSD kích thước ≥ 100x30;
- đã chạy `make` và `make test` trước;
- mở sẵn `docs/ARCHITECTURE.md` để chiếu sơ đồ.

| Bước | Lệnh / thao tác | Nói gì |
|---|---|---|
| 1 | `sh scripts/check_netbsd_env.sh` | môi trường NetBSD 10.1, gcc, curses, librt đều có |
| 2 | `make clean && make` | build bằng make của NetBSD, `-Wall -Wextra -Wpedantic` không cảnh báo |
| 3 | `./threadsync` → menu → `1` → `r` | các thread chuyển trạng thái trực tiếp; join lấy kết quả; cùng PID; thread và process khác nhau về bộ nhớ |
| 4 | module 3, mode `compare` | load/store mất cập nhật (WARN), mutex và atomic đúng tuyệt đối; giải thích vì sao không dùng biến thường (UB) |
| 5 | module 7 | vẽ buffer vòng với H/T; producer chờ khi đầy, consumer chờ khi rỗng; 0 mất, 0 trùng |
| 6 | module 9, strategy `detect` | thread chuyển WAITING, watchdog in chu trình `T1 -(R2)-> T2 ...`, nạn nhân nhả khóa, mọi thread hoàn thành |
| 7 | module 9, strategy `process` | deadlock thật trong process con, watchdog `SIGKILL`; chương trình chính không treo |
| 8 | module 11 → `r` → `b`, `p`, `f`, `:submit file /khong/co`, `x` | dashboard: hàng đợi, worker, trạng thái task; task lỗi thành FAILED; hủy task chưa chạy |
| 9 | `./threadsync benchmark --quick --threads 1,2,4` | số liệu đo thật, CSV trong `results/`; giải thích speedup theo số CPU (module 13 cho biết số CPU) |
| 10 | module 14 (Logs), phím `3` | log có thời gian, mức, tên thread, module |

**Phương án dự phòng** nếu terminal không hỗ trợ curses tốt: dùng `./threadsync --cli` hoặc `./threadsync run <module>`. Nội dung báo cáo giống hệt TUI.

---

## 5. Câu hỏi thường gặp và gợi ý trả lời

1. **Tại sao race demo không dùng `int counter` bình thường?**
   Data race trên biến thường là UB trong C11; compiler có thể gộp vòng lặp, giữ biến trong thanh ghi... Kết quả khi đó không chứng minh được gì. Load/store atomic tạo race *logic* thật mà vẫn có ngữ nghĩa xác định. Bản UB chỉ có trong `race_unsafe.c` và phải chọn rõ.

2. **Nếu chạy trên máy 1 CPU thì race có xuất hiện không?**
   Có thể không, vì thread chỉ bị chuyển ngữ cảnh ở lúc ngắt timer. Tham số `--yield N` gọi `sched_yield()` giữa đọc và ghi để tăng xác suất. Báo cáo nói rõ khi không quan sát được mất cập nhật.

3. **Mutex khác binary semaphore thế nào?**
   Mutex có chủ sở hữu (chỉ người khóa mới mở; ERRORCHECK phát hiện sai), còn semaphore thì không. Semaphore phù hợp đếm tài nguyên và báo hiệu giữa các thread.

4. **Tại sao `pthread_cond_wait` phải nằm trong `while`?**
   Vì spurious wakeup, vì broadcast đánh thức nhiều thread, và vì điều kiện có thể đã bị thread khác thay đổi trước khi thread này lấy lại mutex. Module 6, pha 4, chứng minh điều đó.

5. **Tại sao condvar dùng `CLOCK_MONOTONIC`?**
   Timeout tính theo thời điểm tuyệt đối. Nếu dùng `CLOCK_REALTIME` mà người dùng chỉnh giờ, timeout có thể dài hoặc ngắn bất thường. Nếu hệ thống không hỗ trợ, chương trình quay về REALTIME và báo trong module 13.

6. **Bốn điều kiện deadlock? Mỗi chiến lược phá điều kiện nào?**
   Xem bảng ở mục 1.9.

7. **Khi phát hiện deadlock, sao không unlock mutex của nạn nhân luôn?**
   Mở khóa mutex từ thread không sở hữu là sai (UB với mutex thường, `EPERM` với ERRORCHECK). Nạn nhân chờ bằng `timedlock` theo lát 50 ms, thấy cờ abort thì **tự** nhả khóa của mình.

8. **Tại sao không dùng `pthread_cancel`?**
   Hủy ở điểm bất kỳ có thể để lại mutex đang khóa, bộ nhớ rò rỉ, dữ liệu dở dang. Đồ án dùng hủy hợp tác: thread kiểm tra cờ ở điểm an toàn, dọn dẹp rồi return, sau đó được join.

9. **Process con trong chiến lược `process` có làm treo chương trình không?**
   Không. Cha dùng `poll()` có timeout để đọc pipe; quá `watchdog_ms` thì `kill(SIGKILL)` rồi `waitpid()`, nên không để lại zombie. Deadlock nằm hoàn toàn trong không gian địa chỉ của con.

10. **Thread pool có lợi gì? Số liệu đâu?**
    Benchmark suite `pool` đo thread-per-task so với pool trên cùng số task. Pool tránh chi phí tạo/join lặp lại và giới hạn số thread. Kết quả phụ thuộc máy, nên hãy đọc số liệu đo trên chính máy demo.

11. **Hàng đợi đầy thì sao?**
    `pool_submit(block=true)` chờ trên `not_full` (back-pressure); `block=false` trả `EAGAIN`. Module 10 có tùy chọn `--nonblocking yes` để xem số lần bị từ chối.

12. **Tại sao speedup không bằng N?**
    Có phần tuần tự (tạo thread, gộp kết quả; Amdahl), tải không đều, băng thông bộ nhớ, máy ảo ít vCPU, scheduler. Chương trình báo cáo thực tế, không chỉnh số.

13. **Static và dynamic scheduling khác gì?**
    Static chia đều đoạn liên tiếp. Với bài đếm số nguyên tố, số lớn tốn công hơn nên thread cuối làm lâu nhất. Dynamic cho thread lấy từng khúc nhỏ qua bộ đếm atomic nên cân bằng hơn. Báo cáo in số đơn vị mỗi thread đã xử lý.

14. **Logger có thread-safe không? Có làm chậm worker không?**
    Có. Chuỗi được định dạng **ngoài** khóa; trong khóa chỉ chép vào ring buffer và ghi file. Khóa logger là khóa lá, không bao giờ lấy khóa khác khi đang giữ nó, nên không thể tham gia deadlock.

15. **Vì sao chỉ UI thread được gọi curses?**
    curses không thread-safe. Worker chỉ ghi trạng thái vào monitor (khóa ngắn); UI đọc bản sao rồi vẽ.

16. **Ctrl+C xử lý thế nào?**
    Signal handler chỉ đặt cờ `lock-free atomic integer`, vì chỉ được gọi hàm async-signal-safe trong handler. Mọi vòng chờ đều có timeout ngắn (`ts_pause_ms` chia lát 10 ms), nên thấy cờ ngay, thoát sạch và join đủ thread.

17. **Làm sao biết chương trình không có bug đồng bộ?**
    - Mỗi module tự kiểm chứng kết quả (PASS/FAIL).
    - Có 5 chương trình unit test với watchdog.
    - Có `examples/stress_test.sh` lặp nhiều vòng.
    - Có bộ đếm vi phạm thứ tự khóa.

    Kiểm thử không chứng minh được tuyệt đối là không có bug, nhưng giảm rủi ro đáng kể.

18. **Tại sao không dùng API Linux như epoll, futex?**
    Đề bài yêu cầu chạy trên NetBSD và chỉ dùng POSIX. Đồ án chỉ dùng pthread, semaphore POSIX, `poll`, `fork/exec`, `clock_gettime` và curses.

19. **`-lrt` để làm gì?**
    Trên NetBSD, các hàm semaphore POSIX nằm trong librt. Trên hệ khác có thể không cần (`make RT_LIBS=`).

20. **Registry đầy thì sao?**
    `submit` trả `ENOSPC` với thông báo rõ ràng. Kích thước chỉnh bằng `--max_tasks`, mặc định 8192.

---

## 6. Gợi ý phân công trình bày (nhóm tự điều chỉnh)

| Thành viên | Phần gợi ý |
|---|---|
| Võ Quốc Đạt | tổng quan, kiến trúc (monitor, logger, TUI), module 1–2, demo build trên NetBSD |
| Nguyễn Kỳ Vỹ | module 3–6: race condition, mutex, semaphore, condition variable |
| Nguyễn Phúc An | module 7–9: producer–consumer, reader–writer, deadlock |
| Nguyễn Thành Đô | module 10–12: thread pool, task processing system, benchmark và kiểm thử |

Mỗi người nên tự chạy được mọi module và trả lời được các câu hỏi ở mục 5, không chỉ phần mình.

---

## 7. Thuật ngữ

| Tiếng Anh | Tiếng Việt |
|---|---|
| thread / process | luồng / tiến trình |
| race condition / data race | tranh chấp / tranh chấp dữ liệu (UB) |
| critical section | đoạn găng (vùng tới hạn) |
| mutual exclusion | loại trừ lẫn nhau |
| condition variable / spurious wakeup | biến điều kiện / thức dậy giả |
| bounded buffer / back-pressure | bộ đệm có giới hạn / áp lực ngược |
| deadlock / starvation / livelock | bế tắc / đói tài nguyên / khóa sống |
| wait-for graph | đồ thị chờ |
| lock ordering | thứ tự khóa |
| throughput / latency | thông lượng / độ trễ |
| speedup / efficiency | tăng tốc / hiệu suất |

---

## 8. Checklist trước khi bảo vệ (bắt buộc làm trên NetBSD 10.1)

**Kiểm tra môi trường và build:**
- [ ] `sh scripts/check_netbsd_env.sh` → mọi dòng `[PASS]`.
- [ ] `make clean && make`: không lỗi. Ghi lại cảnh báo nếu có và sửa.
- [ ] `make test` → tất cả PASS. Ghi kết quả thật vào báo cáo; trên NetBSD các test fork/exec không còn SKIPPED.
- [ ] `make cli` và `make debug` build được.

**Chạy thử chương trình:**
- [ ] `./threadsync` mở TUI. Thử phím mũi tên, `Enter`, `q`, `c`, và đổi kích thước cửa sổ.
- [ ] `./threadsync run deadlock --strategy process` → có dòng `[PASS] real deadlock (plain pthread_mutex_lock) detected by the watchdog and the child was killed`, không treo.
- [ ] `./threadsync run threads` → phần thread vs process cho kết quả đúng.
- [ ] `./threadsync benchmark --quick` → có file CSV trong `results/`. Lưu lại để đưa vào báo cáo.
- [ ] `sh examples/stress_test.sh 5` → không có FAILED.

**Nếu có lỗi:** đọc `tests/test_results.log` và `logs/threadsync.log`. Các điểm cần kiểm tra đầu tiên được liệt kê trong mục "Known limitations" của [BUILD_GUIDE.md](BUILD_GUIDE.md).
