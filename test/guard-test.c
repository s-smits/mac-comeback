// The guard's decisions, on every edge, and its view of the real process list.
#define main guard_main
#include "../src/hang-guard.c"
#undef main
#include <math.h>
#include <sys/resource.h>
static int bad;
static void is(const char *what, int ok) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); bad |= !ok; }
#define H(b, q) hung((struct window){b, q, 60, 41})
#define SWAPPED(gb) hung((struct window){98, 8, 60, gb})
#define STAY(c, r, h, want) (want == NULL ? reason_to_stay(c, r, h) == NULL : reason_to_stay(c, r, h) && strstr(reason_to_stay(c, r, h), want))
static int runs_on(pid_t pid) { // also on a busy Mac
  double from = seconds_used(pid);
  for (int i = 0; i < 100; i++) if (usleep(100000), seconds_used(pid) - from > 0.02) return 1;
  return 0;
}
int main(int argc, char **argv) {
  if (argc == 2) for (;;) pause(); // a program of our own to close, see below
  if (argc == 3) for (pid_t child;; waitpid(child, NULL, 0)) posix_spawn(&child, argv[1], NULL, NULL, (char *const[]){argv[1], "nap", NULL}, environ); // and one that brings it back
  is("hangs when nothing starts", H(100, 0)); is("hangs at the limits", H(95, 29));
  is("one quick start does not clear it", H(100, 1)); is("not when half are quick", !H(100, 30)); is("not when it has room", !H(94, 0));
  is("not under full load", !H(100, 58)); is("not idle", !H(3, 59));
  is("restarts when all allows it", STAY(0, 1, 1e9, NULL)); is("and 12 hours after the last", STAY(0, 1, 12.0, NULL));
  is("stays for a program that must finish", STAY(1, 1, 1e9, "a program")); is("stays when it cannot tell", STAY(-1, 1, 1e9, "unknown"));
  is("stays when it would be locked", STAY(0, 0, 1e9, "FileVault")); is("stays within 12 hours", STAY(0, 1, 11.9, "12 hours"));
  is("Wi-Fi counts as online", reaches_out("en0", 0xc0a80137)); is("so does a cable", reaches_out("en4", 0x0a4d002d));
  is("an address it gave itself does not", !reaches_out("en0", 0xa9fe0102)); is("nor does Tailscale", !reaches_out("utun4", 0x6479282a)); is("nor does lo0", !reaches_out("lo0", 0x7f000001));
  is("this Mac has a default route", has_default_route());
  is("this Mac is online", online());
  {
    char at[80] = "";
    for (int s = 0; s <= 650; s++) if (rejoin_now(s)) sprintf(at + strlen(at), "%d ", s);
    is("rejoins after 15, 45, 120, 300 and 600 s", strcmp(at, "15 45 120 300 600 ") == 0);
  }
  is("Wi-Fi backoff schedule is 0, 60, 180, 300, 300 s",
     wifi_backoff_s(0) == 0 && wifi_backoff_s(1) == 60 && wifi_backoff_s(2) == 180 &&
     wifi_backoff_s(3) == 300 && wifi_backoff_s(9) == 300);
  is("Wi-Fi cycle allowed on first attempt and after backoff",
     wifi_cycle_allowed(1000, 0, 0) && wifi_cycle_allowed(61000, 1000, 1) &&
     !wifi_cycle_allowed(60999, 1000, 1) && !wifi_cycle_allowed(180999, 1000, 2) &&
     wifi_cycle_allowed(181000, 1000, 2));
  signal(SIGUSR1, request_recover);
  atomic_store(&want_recover, 0);
  raise(SIGUSR1);
  is("SIGUSR1 requests immediate recovery atomically", atomic_exchange(&want_recover, 0) == 1 && atomic_load(&want_recover) == 0);
  is("hangs from 20 GB of swap", SWAPPED(20)); is("not below it", !SWAPPED(19)); is("not without swap", !SWAPPED(0)); is("99% busy, 42 quick starts and no swap is not hung", !hung((struct window){99, 42, 60, 0}));
  is("52 quick starts are not slow", !slow((struct window){61, 52, 60, 0})); is("40 are", slow((struct window){100, 40, 60, 0}));  is("both measured hangs are one", hung((struct window){100, 18, 60, 41}) && hung((struct window){97, 8, 60, 23}));
  is("full from 95% of the limit", full((struct crowd){95, 0, 0, "", ""})); is("not below it", !full((struct crowd){94, 0, 0, "", ""}));
  is("this Mac is not full", !full(crowd())); struct crowd near = {40, 0, 0, "", "x"};
  compare(&near, "y", 5000, "kern.no-such"); is("a limit it cannot read is never full", near.share == 40);
  compare(&near, "y", 1, "kern.maxproc"); is("keeps the nearest limit", near.share == 40 && *near.of == 'x');
  compare(&near, "y", number("kern.maxproc"), "kern.maxproc"); is("and takes a nearer one", near.share == 100 && *near.of == 'y');
  { int held[200]; unsigned before = number("kern.num_files"); for (int i = 0; i < 200; i++) held[i] = open("/dev/null", O_RDONLY);
    unsigned now = number("kern.num_files"); is("macOS counts open files", now + 100 >= before + 200); for (int i = 0; i < 200; i++) close(held[i]); }
  { // 200 programs of one kind, half of them ended and not collected: both kinds count
    unsigned before = crowd().programs; pid_t many[200]; char *const nap[] = {"/bin/sleep", "20.0817", NULL};
    for (int i = 0; i < 200; i++) if ((many[i] = fork()) == 0) { if (i % 2) _exit(0); execv(nap[0], nap); _exit(1); }
    sleep(1); struct crowd c = crowd();
    is("counts running and ended programs of one user", getuid() < 500 || c.programs + 40 >= before + 200);
    is("names the program there is most of", c.alike >= 100 && strcmp(c.name, "") != 0); printf("     %s\n", shown((struct window){0}, c));
    for (int i = 0; i < 200; i++) kill(many[i], SIGKILL), waitpid(many[i], NULL, 0);
  }
  is("one kind from half of what a user may have", one_kind((struct crowd){96, 900, 667, "", ""}, 1333)); is("not below it", !one_kind((struct crowd){96, 900, 666, "", ""}, 1333));
  is("nor when the limit is unknown", !one_kind((struct crowd){96, 900, 900, "", ""}, 0));
  { // closes every program of one name and nothing else; the name is ours alone
    char copy[300], other[300]; snprintf(copy, sizeof copy, "%s-nap", argv[0]); snprintf(other, sizeof other, "%s-stay", argv[0]);
    char *const make[] = {"/bin/cp", argv[0], copy, NULL}, *const make2[] = {"/bin/cp", argv[0], other, NULL}, *const nap[] = {copy, "nap", NULL}, *const stay[] = {other, "nap", NULL};
    run(make); run(make2); pid_t naps[20], stays; int ended = 0;
    for (int i = 0; i < 20; i++) posix_spawn(&naps[i], copy, NULL, NULL, nap, environ);
    posix_spawn(&stays, other, NULL, NULL, stay, environ); sleep(1);
    int closed = close_kind("guard-test-nap", NULL); for (int i = 0; i < 20; i++) { int s; ended += waitpid(naps[i], &s, 0) == naps[i] && WIFSIGNALED(s); }
    is("closes all of one kind", getuid() < 500 || (closed == 20 && ended == 20)); is("and no other", kill(stays, 0) == 0 && waitpid(stays, NULL, WNOHANG) == 0);
    kill(stays, SIGKILL); waitpid(stays, NULL, 0);
    char *const again[] = {other, copy, "again", NULL}; int s; char named[] = "/tmp/guard-keep.XXXXXX"; int k = mkstemp(named); dprintf(k, "guard-test-stay x\n"); close(k);
    posix_spawn(&stays, other, NULL, NULL, again, environ); sleep(1);
    close_kind("guard-test-nap", NULL); sleep(1); is("a program that starts them brings them back", close_kind("guard-test-nap", named) >= (getuid() >= 500) && waitpid(stays, &s, WNOHANG) == 0); sleep(1);
    close_kind("guard-test-nap", "/var/empty/nothing"); sleep(1); is("until it is closed as well, unless it is to be kept", getuid() < 500 || waitpid(stays, &s, WNOHANG) == stays);
    close_kind("guard-test-nap", NULL); if (getuid() < 500) kill(stays, SIGKILL); unlink(named); unlink(copy); unlink(other);
  }
  pid_t child; char *const sleeper[] = {"/bin/sleep", "20.0815", NULL};
  posix_spawn(&child, sleeper[0], NULL, NULL, sleeper, environ); sleep(1);
  is("sees a program by its name and arguments", keeps("sleep", "20.0815") == 1); is("not with other arguments", keeps("sleep", "20.0816") == 0);
  is("nor under another name", keeps("slee", "20.0815") == 0);
  char file[] = "/tmp/guard-test.XXXXXX"; int f = mkstemp(file);
  is("cannot tell from an empty file", must_finish(file) == -1); is("nor closes anything then", is_kept(file, "caffeinate"));
  dprintf(f, "sleep 20.0815\n"); is("reads the program and its text from the file", must_finish(file) == 1); is("never closes that program", is_kept(file, "sleep")); is("but another one", !is_kept(file, "caffeinate"));
  ftruncate(f, 0); lseek(f, 0, SEEK_SET); dprintf(f, "sleep 20.0816\n"); is("and sees that it does not run", must_finish(file) == 0);
  close(f); unlink(file); is("without the file nothing has to finish", must_finish(file) == 0); kill(child, SIGTERM);
  // Held still like audiomxd, but on a program of our own that never rests.
  char *const busy[] = {"/usr/bin/yes", NULL}; posix_spawn_file_actions_t quiet; posix_spawn_file_actions_init(&quiet);
  posix_spawn_file_actions_addopen(&quiet, 1, "/dev/null", O_WRONLY, 0); posix_spawn(&child, busy[0], &quiet, NULL, busy, environ); usleep(300000);
  is("finds a program by its path", find("/usr/bin/yes") > 0); is("finds none that does not run", find("/usr/bin/no-such") == 0);
  double at;
  is("10% of a core is a loop", loops(6, 60)); is("less is not", !loops(5.9, 60));
  atomic_store(&slowed, child); int alone = nobody_logged_in(); hold("/usr/bin/yes");
  is("holds it only while nobody is logged in", atomic_load(&slowed) == (alone ? child : 0));
  kill(child, SIGSTOP); atomic_store(&slowed, child); usleep(100000); at = seconds_used(child); sleep(1); is("held, it uses nothing", seconds_used(child) - at < 0.01);
  let_go(); is("let go, it runs on", runs_on(child) && atomic_load(&slowed) == 0);
  atomic_store(&slowed, child); hold("/usr/bin/true"); is("leaves a number alone that became another program", atomic_load(&slowed) == 0); is("and that one keeps running", runs_on(child));
  // Bluetooth hold uses the same stop/release safety: paused until login or let_go(), never touches a recycled pid.
  hold_bt_stopped("/usr/bin/yes"); is("holds a target stopped like bluetoothd", atomic_load(&bt_held) == child);
  usleep(100000); at = seconds_used(child); sleep(1); is("held like bluetoothd, it uses nothing", seconds_used(child) - at < 0.01);
  release_bt_if_logged_in("/usr/bin/yes");
  is("releases bluetoothd hold on login", atomic_load(&bt_held) == (alone ? child : 0));
  if (alone) { let_go(); is("let_go releases bluetoothd hold", atomic_load(&bt_held) == 0 && runs_on(child)); }
  else { is("released on login, it runs on", runs_on(child)); }
  atomic_store(&bt_held, child); release_bt_if_logged_in("/usr/bin/true");
  is("clears bluetoothd hold if pid became another program", atomic_load(&bt_held) == 0 && runs_on(child));
  kill(child, SIGSTOP); usleep(100000); at = seconds_used(child); kill(child, SIGKILL); struct rusage bill; int end; wait4(child, &end, 0, &bill);
  is("measures processor time as the kernel does", fabs(at - (bill.ru_utime.tv_sec + bill.ru_stime.tv_sec + (bill.ru_utime.tv_usec + bill.ru_stime.tv_usec) / 1e6)) < 0.01);
  return bad;
}
