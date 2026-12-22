#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <time.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <signal.h>
#include <stdint.h>
#include <util.h>

int main(int argc, char **argv) {
  if (argc == 4 && !strcmp(argv[3], "--fixture-helper")) {
    pid_t child = fork();
    if (child < 0) return 6;
    if (!child) {
      execl("./esbuild", "esbuild", "idle", NULL);
      _exit(7);
    }
    int status;
    return waitpid(child, &status, 0) == child ? 0 : 9;
  }
  if (argc >= 3 && (!strcmp(argv[1], "relay") || !strcmp(argv[1], "detached-gate"))) {
    pid_t child = fork();
    if (child < 0) return 6;
    if (!child) {
      if (!strcmp(argv[1], "detached-gate") && setsid() < 0) _exit(7);
      execv(argv[2], argv + 2);
      _exit(8);
    }
    int status;
    return waitpid(child, &status, 0) == child ? 0 : 9;
  }
  if (argc >= 3 && !strcmp(argv[1], "agent-pty")) {
    int master, status;
    pid_t child = forkpty(&master, NULL, NULL, NULL);
    if (child < 0) return 6;
    if (!child) {
      execv(argv[2], argv + 2);
      _exit(7);
    }
    printf("%d\n", child);
    fflush(stdout);
    getchar(); // Parent owns and reaps the separate session, even on driver EOF.
    kill(-child, SIGKILL); // Include a wrapped worker in this fixture session.
    close(master);
    return waitpid(child, &status, 0) == child ? 0 : 8;
  }
  if (argc >= 4 && !strcmp(argv[1], "test") && !strcmp(argv[3], "deadline")) {
    if (getchar() != 'g')
      return 1;
    for (int i = 0; i < 4; i++) {
      pid_t child = fork();
      if (child < 0)
        return 2;
      if (child == 0) {
        execl("./bun.native", "bun.native", "--no-env-file", "--eval", "deadline", NULL);
        _exit(3);
      }
      printf("%d\n", child);
    }
    fflush(stdout);
    for (int i = 0; i < 4; i++) {
      int status;
      if (wait(&status) < 0 || status)
        return 4;
    }
    return 0;
  }
  /* Like a real test runner: a socket and a helper within milliseconds. */
  if (argc == 3 && !strcmp(argv[1], "test") && !strcmp(argv[2], "escape")) {
    FILE *log = fopen("started", "a");
    if (!log) return 2;
    fprintf(log, "%d\n", getpid());
    fclose(log);
    if (socket(AF_INET, SOCK_STREAM, 0) < 0) return 3;
    pid_t child = fork();
    if (child < 0) return 4;
    if (!child) {
      while (getppid() != 1 && access("finish", F_OK)) usleep(20000);
      _exit(0);
    }
    size_t len = 40 * 1024 * 1024;
    volatile unsigned char *heap = malloc(len);
    if (!heap) return 5;
    for (size_t i = 0; i < len; i += 4096) heap[i] = 1;
    while (access("finish", F_OK)) usleep(20000);
    waitpid(child, NULL, 0);
    puts("clean output");
    return 23;
  }
  int timed = argc == 4 && !strcmp(argv[2], "--eval") && !strcmp(argv[3], "deadline");
  if (argc > 1 && !strcmp(argv[1], "cpu")) {
    volatile uint64_t work = 1;
    while (1)
      work = work * 1664525 + 1013904223;
  }
  if (timed || (argc > 1 && !strcmp(argv[1], "memory"))) {
    size_t len = 48 * 1024 * 1024;
    volatile unsigned char *heap = malloc(len);
    if (!heap)
      return 2;
    for (size_t i = 0; i < len; i += 4096)
      heap[i] = (unsigned char)(i / 4096);
  }
  if (timed) {
    for (int i = 0; i < 1000; i++) {
      if (!access("complete", F_OK))
        return 0;
      usleep(20000);
    }
    return 5;
  }
  if (argc > 1 && !strcmp(argv[1], "socket")) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
      return 3;
  }
  if (argc > 1 && (!strcmp(argv[1], "spawn") || !strcmp(argv[1], "render") ||
                   !strcmp(argv[1], "busy-render"))) {
    pid_t child = fork();
    if (child < 0)
      return 4;
    if (child == 0) {
      if (!strcmp(argv[1], "spawn"))
        execl("bin/newtool", "newtool", "memory", NULL);
      else
        execl("Example.app/Contents/Frameworks/Renderer", "Renderer",
              !strcmp(argv[1], "render") ? "memory" : "cpu", "--type=renderer", NULL);
      _exit(2);
    }
    printf("%d\n", child);
    fflush(stdout);
    int status = 0;
    return waitpid(child, &status, 0) < 0 ? 3 : 0;
  }
  if (argc > 1 && !strcmp(argv[1], "fork")) {
    pid_t child = fork();
    if (child < 0)
      return 4;
    if (child == 0) {
      while (getppid() != 1)
        usleep(20000);
      return 0;
    }
    waitpid(child, NULL, 0);
    return 0;
  }
  if (argc > 1 && !strcmp(argv[1], "gate")) {
    printf("%d\n", getpid());
    fflush(stdout);
    for (int i = 0; i < 500; i++) {
      if (access("finish", F_OK) == 0) {
        puts("clean output");
        return 23;
      }
      usleep(20000);
    }
    return 42;
  }
  sleep(60);
  return 0;
}
