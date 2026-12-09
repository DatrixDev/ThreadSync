# logs/

ThreadSync writes its log here at run time: `logs/threadsync.log`
(rotated to `threadsync.log.old` when it grows past 4 MB).

Every line has the form

    2026-12-08 21:21:44.212 [WARN ] [Worker-01] [TaskSys] Task #21 FAILED: ...

i.e. wall-clock time, level, logical thread name, module, message.
The folder is created automatically if it is missing; it is empty in the
source package on purpose.
