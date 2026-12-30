// Restarts a Mac that has hung for some minutes, and brings its Wi-Fi back when nobody is logged in.
//
//   hang-guard <minutes>   guard; restart after that many hung minutes in a row
//   hang-guard sample      print one measurement of ten seconds and stop
//
// It never restarts the Mac while the program named in the file `keep` runs with the text after it in its
// arguments. That text does not stand in the arguments here: `pgrep -f` would take the guard for the program.
//
// A minute is hung in one of two ways: the Mac is overloaded, or it is full.
//
// Overloaded: every second it starts /usr/bin/true. A minute counts when the processor is at least BUSY % in use, at
// least SWAP GB is swapped out, and fewer than half of its seconds brought a start within QUICK ms. One
// better minute starts the count again. For this way all three are needed. Measured on Airs with 8 and 16 GB: truly hung,
// 96 to 100% busy with 0 to 18 quick starts a minute; at load 260 without swap, 99% busy with 40 of them and
// still usable. The Mac's own SSH says too little: it still greeted within 10 s in 11 of 13 hung minutes.
//
// Full: FULL % or more is taken of the programs macOS allows one user, of the programs it allows in all, or of
// the files it lets all programs open. Then nothing starts any more, SSH commands and sudo included, on a Mac that
// may be idle otherwise. Two Airs with 8 GB stood like that for more than a day. This guard runs as root, for which
// the limit of one user does not hold, so its own starts stay quick and it has to count instead.
//
// When one kind of program fills half of what a user may have, it closes that kind first and looks again a minute
// later, CLOSINGS times at most. From the second time on it also closes what started them, or they come straight
// back. That needs no restart, so it also helps a Mac that would stay locked. While the program in `keep` runs with
// its text, nothing of that name is closed.
//
// It is one program that stays in memory and starts nothing to decide: under that load a script run by
// launchd every minute did not finish one look in 7 minutes.
//
// It only logs when the Mac would stay locked at FileVault (no file `returns`, which comeback.sh writes once
// a stored password works) and within APART_HOURS of its previous restart. It asks again every minute, so a
// Mac that still hangs once that reason has gone is restarted then.
//
// While nobody is logged in and the Mac has had no address for a minute, it ends Bluetooth until the link
// returns (up to 12 s) and then holds Bluetooth stopped until somebody logs in, so macOS 27 cannot jam
// 2.4 GHz again once Bluetooth restarts. It also starts the Tailscale app locally once online, so a changed
// DHCP address never leaves Tailscale stopped. README.md says why.
//
// While nobody is logged in, it slows down an audiomxd that takes LOOP % of a processor core or more: macOS 27
// then calls a helper without a pause that only works for a logged-in user. It may run 10 ms of every second, so
// that nothing waits for it for good, and freely again within a second of a login.
//
// At every start it switches off sleep with the lid closed, which macOS 27 forgets at a restart.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <net/if.h>
#include <net/route.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define LIB "/usr/local/libexec/mac-comeback/"
#define STATE "/var/db/mac-comeback"
#define BT_MARK STATE "/bt-paused"
#define AUDIO "/usr/libexec/audiomxd"
#define BT "/usr/sbin/bluetoothd"
enum { BUSY = 95, SWAP = 20, QUICK = 500, FULL = 95, CLOSINGS = 3, APART_HOURS = 12, LOOP = 10, CHECK_SEC = 30 };

extern char **environ;
static _Atomic unsigned quick; // starts within QUICK ms in this window

static uint64_t now_ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000; }

static void say(const char *format, ...) {
  char line[400], stamp[32];
  time_t t = time(NULL);
  struct tm local;
  strftime(stamp, sizeof stamp, "%F %T", localtime_r(&t, &local));
  int n = snprintf(line, sizeof line, "%s ", stamp);
  va_list rest;
  va_start(rest, format);
  n += vsnprintf(line + n, sizeof line - n - 1, format, rest);
  va_end(rest);
  line[n++] = '\n';
  (void)!write(STDOUT_FILENO, line, n);
}

static int run_quiet(char *const argv[]) {
  pid_t child;
  int status;
  posix_spawn_file_actions_t act;
  posix_spawn_file_actions_init(&act);
  posix_spawn_file_actions_addopen(&act, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
  posix_spawn_file_actions_addopen(&act, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
  int err = posix_spawn(&child, argv[0], &act, NULL, argv, environ);
  posix_spawn_file_actions_destroy(&act);
  if (err != 0) return -1;
  return waitpid(child, &status, 0) == child ? status : -1;
}

static int run(char *const argv[]) {
  pid_t child;
  int status;
  if (posix_spawn(&child, argv[0], NULL, NULL, argv, environ) != 0) return -1;
  return waitpid(child, &status, 0) == child ? status : -1;
}

// An ordinary thread, so that it waits as long as any other program does.
static void *prober(void *unused) {
  char *const argv[] = {"/usr/bin/true", NULL};
  for (;;) {
    uint64_t at = now_ms();
    if (run(argv) == 0 && now_ms() - at < QUICK) atomic_fetch_add(&quick, 1);
    sleep(1);
  }
  return unused;
}

// Close everything that is not the system's own. Without this, two of five shutdowns ended in a crash: at
// 44 swap files macOS killed launchd, and the locked Mac then had no Wi-Fi to be unlocked over.
static void close_programs(int signal) {
  static pid_t pids[8192];
  int n = proc_listallpids(pids, sizeof pids);
  for (int i = 0; i < n; i++) {
    struct proc_bsdinfo p;
    if (proc_pidinfo(pids[i], PROC_PIDTBSDINFO, 0, &p, sizeof p) == sizeof p && p.pbi_uid >= 500) kill(pids[i], signal);
  }
}

static void *restarter(void *unused) {
  char *const argv[] = {"/sbin/shutdown", "-r", "now", NULL};
  run(argv);
  return unused;
}

static int reaches_out(const char *name, uint32_t address) { // a cable or Wi-Fi with an address it was given
  return strncmp(name, "en", 2) == 0 && address >> 16 != 0xa9fe; // 169.254 a Mac gives itself
}

static size_t sa_step(const struct sockaddr *sa) {
  return sa->sa_len > 0 ? (1 + ((sa->sa_len - 1) | (sizeof(uint32_t) - 1))) : sizeof(uint32_t);
}

// Finds the active IPv4 default gateway route (0.0.0.0/0).
// Prevents point-to-point cluster links (e.g. a gateway-less en* cable) from hiding a dead Wi-Fi link.
static int default_gateway(struct in_addr *gw) {
  int mib[] = {CTL_NET, PF_ROUTE, 0, AF_INET, NET_RT_DUMP, 0};
  size_t need = 0;
  if (sysctl(mib, 6, NULL, &need, NULL, 0) != 0 || need == 0) return 0;
  char *buf = malloc(need);
  if (buf == NULL) return 0;
  int found = 0;
  if (sysctl(mib, 6, buf, &need, NULL, 0) == 0) {
    for (char *p = buf; p + sizeof(struct rt_msghdr) <= buf + need;) {
      struct rt_msghdr *rtm = (struct rt_msghdr *)(void *)p;
      if (rtm->rtm_msglen == 0 || p + rtm->rtm_msglen > buf + need) break;
      if ((rtm->rtm_flags & (RTF_UP | RTF_GATEWAY)) == (RTF_UP | RTF_GATEWAY) &&
          (rtm->rtm_addrs & (RTA_DST | RTA_GATEWAY)) == (RTA_DST | RTA_GATEWAY)) {
        char *ap = p + sizeof(struct rt_msghdr), *end = p + rtm->rtm_msglen;
        const struct sockaddr_in *dst = NULL, *gate = NULL, *mask = NULL;
        for (int bit = 1; bit <= RTA_NETMASK && ap + sizeof(struct sockaddr) <= end; bit <<= 1) {
          if (!(rtm->rtm_addrs & bit)) continue;
          const struct sockaddr *sa = (const struct sockaddr *)(void *)ap;
          if (bit == RTA_DST && sa->sa_family == AF_INET) dst = (const struct sockaddr_in *)(void *)sa;
          if (bit == RTA_GATEWAY && sa->sa_family == AF_INET) gate = (const struct sockaddr_in *)(void *)sa;
          if (bit == RTA_NETMASK && sa->sa_family == AF_INET) mask = (const struct sockaddr_in *)(void *)sa;
          ap += sa_step(sa);
        }
        if (dst != NULL && dst->sin_addr.s_addr == 0 && (mask == NULL || mask->sin_addr.s_addr == 0) &&
            gate != NULL && gate->sin_addr.s_addr != 0) {
          if (gw != NULL) *gw = gate->sin_addr;
          found = 1;
          break;
        }
      }
      p += rtm->rtm_msglen;
    }
  }
  free(buf);
  return found;
}

static int has_default_route(void) { return default_gateway(NULL); }

static int has_tailscale(void) {
  return access("/Applications/Tailscale.app/Contents/MacOS/Tailscale", X_OK) == 0 ||
         access("/opt/homebrew/bin/tailscale", X_OK) == 0 ||
         access("/usr/local/bin/tailscale", X_OK) == 0;
}

static int gateway_answers(void) {
  struct in_addr gw;
  char ip[INET_ADDRSTRLEN];
  if (!default_gateway(&gw) || inet_ntop(AF_INET, &gw, ip, sizeof ip) == NULL) return 0;
  char *const argv[] = {"/sbin/ping", "-n", "-q", "-c", "1", "-t", "2", ip, NULL};
  return run_quiet(argv) == 0;
}

static int online(void) {
  struct ifaddrs *all, *one;
  int found = 0;
  if (getifaddrs(&all) != 0) return 1;
  for (one = all; one != NULL; one = one->ifa_next)
    if (one->ifa_addr != NULL && one->ifa_addr->sa_family == AF_INET)
      found |= reaches_out(one->ifa_name, ntohl(((struct sockaddr_in *)(void *)one->ifa_addr)->sin_addr.s_addr));
  freeifaddrs(all);
  return found && has_default_route();
}

static int nobody_logged_in(void) {
  struct stat screen;
  return stat("/dev/console", &screen) == 0 && screen.st_uid < 500;
}

static _Atomic pid_t slowed;        // the audiomxd that is held still, 0 for none
static _Atomic pid_t bt_held;       // the bluetoothd held stopped until login, 0 for none
static _Atomic int want_bt_stop;    // 1 while bluetoothd must stay paused until somebody logs in
static _Atomic int ts_busy;         // 1 while local recovery/health check is running
static _Atomic int rejoin_busy;     // 1 while offline rejoiner is running
static _Atomic int want_recover;    // 1 when SIGUSR1 requested immediate recovery
static _Atomic int ts_ok_logged;    // 1 once healthy check has been logged since last outage
static _Atomic unsigned wifi_fails; // consecutive failed Wi-Fi cycles for backoff
static _Atomic uint64_t wifi_last_ms;

static void request_recover(int signal) {
  (void)signal;
  atomic_store(&want_recover, 1);
}

static unsigned wifi_backoff_s(unsigned fails) {
  static const unsigned delays[] = {0, 60, 180, 300};
  return fails < 4 ? delays[fails] : 300;
}

static int wifi_cycle_allowed(uint64_t now, uint64_t last, unsigned fails) {
  unsigned wait_s = wifi_backoff_s(fails);
  if (wait_s == 0 || last == 0) return 1;
  return now >= last && (now - last) >= (uint64_t)wait_s * 1000ull;
}

static void wifi_device(char *buf, size_t len) {
  snprintf(buf, len, "en0");
  FILE *fp = popen("/usr/sbin/networksetup -listallhardwareports 2>/dev/null", "r");
  if (fp == NULL) return;
  char line[256];
  int next_is_wifi = 0;
  while (fgets(line, sizeof line, fp) != NULL) {
    if (strstr(line, "Hardware Port: Wi-Fi") != NULL) {
      next_is_wifi = 1;
    } else if (next_is_wifi && strncmp(line, "Device: ", 8) == 0) {
      char *dev = line + 8;
      size_t n = strcspn(dev, " \t\r\n");
      if (n > 0 && n < len) {
        memcpy(buf, dev, n);
        buf[n] = '\0';
      }
      break;
    }
  }
  pclose(fp);
}

static int is_at(pid_t pid, const char *path) {
  char at[PROC_PIDPATHINFO_MAXSIZE];
  return pid > 0 && proc_pidpath(pid, at, sizeof at) > 0 && strcmp(at, path) == 0;
}

static pid_t find(const char *path) {
  static pid_t pids[8192];
  int n = proc_listallpids(pids, sizeof pids);
  for (int i = 0; i < n; i++)
    if (is_at(pids[i], path)) return pids[i];
  return 0;
}

static void hold_bt_stopped(const char *path) {
  pid_t pid = find(path);
  if (pid <= 0 || !is_at(pid, path)) return;
  if (kill(pid, SIGSTOP) == 0) atomic_store(&bt_held, pid);
}

static void pause_bt_until_login(void) {
  atomic_store(&want_bt_stop, 1);
  int f = open(BT_MARK, O_CREAT | O_WRONLY | O_TRUNC, 0644);
  if (f >= 0) close(f);
  char *const argv[] = {"/usr/bin/killall", "-q", "-9", "bluetoothd", NULL};
  run(argv); // reset any active 2.4 GHz scan; hold() catches the fresh pid even after launchd's 10 s throttle
  usleep(300000);
  hold_bt_stopped(BT);
}

static int cycle_wifi(void) {
  uint64_t now = now_ms();
  uint64_t last = atomic_load(&wifi_last_ms);
  unsigned fails = atomic_load(&wifi_fails);
  if (!wifi_cycle_allowed(now, last, fails)) {
    say("Wi-Fi cycle skipped (backoff %u s)", wifi_backoff_s(fails));
    return 0;
  }
  atomic_store(&wifi_last_ms, now);
  atomic_store(&wifi_fails, fails + 1);

  char dev[32];
  wifi_device(dev, sizeof dev);
  char *const off[] = {"/usr/sbin/networksetup", "-setairportpower", dev, "off", NULL};
  char *const on[] = {"/usr/sbin/networksetup", "-setairportpower", dev, "on", NULL};
  say("cycling Wi-Fi on %s", dev);
  run_quiet(off);
  sleep(2);
  run_quiet(on);
  for (int i = 0; i < 12 && !online(); i++) sleep(1);
  if (!online()) {
    say("Wi-Fi cycled (%s): still no default route", dev);
    return 0;
  }
  char *const ts_argv[] = {"/bin/bash", LIB "tailscale-up.sh", NULL};
  int use_ts = has_tailscale() && access(LIB "tailscale-up.sh", R_OK) == 0;
  if (use_ts ? (run(ts_argv) == 0) : gateway_answers()) {
    atomic_store(&wifi_fails, 0);
    atomic_store(&ts_ok_logged, 1);
    say("Wi-Fi cycled (%s): recovered", dev);
    return 1;
  }
  say("Wi-Fi cycled (%s): link still unhealthy", dev);
  return 0;
}

static void *tailscale_starter(void *arg) {
  int forced = (int)(intptr_t)arg;
  char *const argv[] = {"/bin/bash", LIB "tailscale-up.sh", NULL};
  int use_ts = has_tailscale() && access(LIB "tailscale-up.sh", R_OK) == 0;
  int ok = forced ? 0 : (use_ts ? (run(argv) == 0) : gateway_answers());
  if (ok) {
    atomic_store(&wifi_fails, 0);
    if (use_ts && atomic_exchange(&ts_ok_logged, 1) == 0) say("checked Tailscale locally");
  } else if (online()) {
    atomic_store(&ts_ok_logged, 0);
    if (forced) say("recovery requested: pausing Bluetooth / cycling Wi-Fi");
    else say("%s failed while online: attempting recovery", use_ts ? "Tailscale" : "gateway check");
    int recovered = 0;
    if (nobody_logged_in() && atomic_load(&want_bt_stop) == 0) {
      pause_bt_until_login();
      if (!forced && (use_ts ? (run(argv) == 0) : gateway_answers())) {
        atomic_store(&wifi_fails, 0);
        atomic_store(&ts_ok_logged, 1);
        say("%s recovered after pausing Bluetooth", use_ts ? "Tailscale" : "network");
        recovered = 1;
      }
    }
    if (!recovered) cycle_wifi();
  }
  atomic_store(&ts_busy, 0);
  return NULL;
}

static void start_tailscale(int forced) {
  if (atomic_exchange(&ts_busy, 1) != 0) return;
  pthread_t thread;
  if (pthread_create(&thread, NULL, tailscale_starter, (void *)(intptr_t)forced) == 0) pthread_detach(thread);
  else atomic_store(&ts_busy, 0);
}

static void *rejoiner(void *unused) {
  char *const argv[] = {"/usr/bin/killall", "-q", "-9", "bluetoothd", NULL};
  if (nobody_logged_in()) {
    for (int i = 0; i < 6 && !online(); i++) run(argv), sleep(1);
    for (int i = 0; i < 6 && !online(); i++) sleep(1);
  }
  if (!online()) cycle_wifi();
  if (online()) {
    if (nobody_logged_in()) {
      pause_bt_until_login();
      say("back on the network (Bluetooth paused until login)");
    } else {
      say("back on the network");
    }
    start_tailscale(0);
  } else {
    say("still no network");
  }
  atomic_store(&rejoin_busy, 0);
  return unused;
}

static void start_rejoin(void) {
  if (atomic_exchange(&rejoin_busy, 1) != 0) return;
  pthread_t thread;
  if (pthread_create(&thread, NULL, rejoiner, NULL) == 0) pthread_detach(thread);
  else atomic_store(&rejoin_busy, 0);
}

// Seconds-granularity offline retry schedule: 15 s, 45 s, 120 s, then every 300 s.
static int rejoin_now(int offline_sec) {
  return offline_sec == 15 || offline_sec == 45 || offline_sec == 120 ||
         (offline_sec >= 300 && (offline_sec - 300) % 300 == 0);
}

static double seconds_used(pid_t pid) { // processor time since its start
  struct proc_taskinfo t;
  mach_timebase_info_data_t base;
  mach_timebase_info(&base);
  if (proc_pidinfo(pid, PROC_PIDTASKINFO, 0, &t, sizeof t) != sizeof t) return 0;
  return (double)(t.pti_total_user + t.pti_total_system) * base.numer / base.denom / 1e9;
}

static void let_go(void) {
  atomic_store(&want_bt_stop, 0);
  pid_t pid = atomic_exchange(&slowed, 0);
  if (pid > 0) kill(pid, SIGCONT);
  pid = atomic_exchange(&bt_held, 0);
  if (pid > 0) kill(pid, SIGCONT);
}

static void let_go_and_stop(int signal) { // launchd ends this program: nothing may stay held
  let_go();
  _exit(128 + signal);
}

static void release_bt_if_logged_in(const char *path) {
  pid_t pid = atomic_load(&bt_held);
  if (pid > 0 && !is_at(pid, path)) {
    atomic_store(&bt_held, 0);
    pid = 0;
  }
  if (!nobody_logged_in()) {
    int was = atomic_exchange(&want_bt_stop, 0);
    if (pid > 0 || was) {
      atomic_store(&bt_held, 0);
      unlink(BT_MARK);
      if (pid > 0) kill(pid, SIGCONT);
      say("somebody logged in: Bluetooth runs again");
    }
    return;
  }
  if (atomic_load(&want_bt_stop) && pid == 0) {
    hold_bt_stopped(path);
    if (atomic_load(&bt_held) > 0) say("paused respawned Bluetooth until login");
  }
}

static void hold(const char *path) { // once a second
  release_bt_if_logged_in(BT);
  pid_t pid = atomic_load(&slowed);
  if (pid == 0) return;
  if (!is_at(pid, path)) { // it ended; its number may be another program's by now
    atomic_store(&slowed, 0);
    return;
  }
  kill(pid, SIGCONT);
  if (!nobody_logged_in()) {
    atomic_store(&slowed, 0);
    say("somebody logged in: audiomxd runs freely");
    return;
  }
  usleep(10000);
  kill(pid, SIGSTOP);
}

static int loops(double used, int seconds) { return used * 100 >= LOOP * seconds; }

static void go_first(void) { // this thread ahead of all ordinary work; it needs microseconds a second
  mach_timebase_info_data_t base;
  mach_timebase_info(&base);
  uint32_t ms = (uint32_t)(1000000ull * base.denom / base.numer);
  thread_time_constraint_policy_data_t policy = {1000 * ms, 2 * ms, 10 * ms, 1};
  thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                    (thread_policy_t)&policy, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
}

struct window { unsigned busy, quick, seconds, swap; };

static unsigned swap_gb(void) {
  struct xsw_usage swap;
  size_t size = sizeof swap;
  return sysctlbyname("vm.swapusage", &swap, &size, NULL, 0) == 0 ? (unsigned)(swap.xsu_used >> 30) : 0;
}

static void tick_network(int *offline_sec, int *online_sec) {
  if (atomic_exchange(&want_recover, 0) != 0) {
    *online_sec = 0;
    start_tailscale(1);
  }
  if (online()) {
    if (*offline_sec > 0) {
      *offline_sec = 0;
      *online_sec = 0;
      start_tailscale(0);
    } else if (++(*online_sec) >= CHECK_SEC) {
      *online_sec = 0;
      start_tailscale(0);
    }
  } else {
    *online_sec = 0;
    (*offline_sec)++;
    if (rejoin_now(*offline_sec)) {
      say("no network for %d s: recovering Wi-Fi", *offline_sec);
      start_rejoin();
    }
  }
}

static struct window watch_mode(int seconds, int *offline_sec, int *online_sec) {
  host_cpu_load_info_data_t a, b;
  mach_msg_type_number_t n = HOST_CPU_LOAD_INFO_COUNT;
  host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, (host_info_t)&a, &n);
  atomic_store(&quick, 0);
  for (int i = 0; i < seconds; i++) {
    sleep(1);
    hold(AUDIO); // awake every second, so its pages stay in memory
    if (offline_sec != NULL && online_sec != NULL) tick_network(offline_sec, online_sec);
  }
  n = HOST_CPU_LOAD_INFO_COUNT;
  host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, (host_info_t)&b, &n);
  uint64_t all = 0, idle = b.cpu_ticks[CPU_STATE_IDLE] - a.cpu_ticks[CPU_STATE_IDLE];
  for (int i = 0; i < CPU_STATE_MAX; i++) all += b.cpu_ticks[i] - a.cpu_ticks[i];
  return (struct window){all ? (unsigned)(100 - 100 * idle / all) : 0, atomic_load(&quick), (unsigned)seconds, swap_gb()};
}

static struct window watch(int seconds) { return watch_mode(seconds, NULL, NULL); }

// The limit that is nearest and the % of it taken, the programs of the user with the most, and the most of one kind.
struct crowd { unsigned share, programs, alike; char name[MAXCOMLEN + 1]; const char *of; };

static unsigned number(const char *name) {
  int value = 0;
  size_t size = sizeof value;
  return sysctlbyname(name, &value, &size, NULL, 0) == 0 && value > 0 ? (unsigned)value : 0;
}

static void compare(struct crowd *c, const char *of, unsigned taken, const char *limit) {
  unsigned most = number(limit), share = most ? (unsigned)(taken * 100ull / most) : 0;
  if (share > c->share) c->share = share, c->of = of;
}

static int by_user_and_name(const void *a, const void *b) {
  const struct proc_bsdinfo *p = a, *q = b;
  if (p->pbi_ruid != q->pbi_ruid) return p->pbi_ruid < q->pbi_ruid ? -1 : 1;
  return strncmp(p->pbi_comm, q->pbi_comm, MAXCOMLEN);
}

static struct crowd crowd(void) {
  static pid_t pids[1 << 15];
  static struct proc_bsdinfo of[1 << 15];
  int n = proc_listallpids(pids, sizeof pids), users = 0;
  for (int i = 0; i < n; i++) // the 1 asks for ended programs too: until their parent collects them they count
    if (proc_pidinfo(pids[i], PROC_PIDTBSDINFO, 1, &of[users], sizeof *of) == sizeof *of && of[users].pbi_ruid >= 500) users++;
  qsort(of, users, sizeof *of, by_user_and_name);
  struct crowd c = {0, 0, 0, "", "any limit"};
  for (int i = 0, user = 0, same = 0; i < users; i++) {
    if (of[i].pbi_ruid != of[user].pbi_ruid) user = i;
    if (by_user_and_name(&of[i], &of[same]) != 0) same = i;
    unsigned programs = i - user + 1, alike = i - same + 1;
    if (programs > c.programs) c.programs = programs;
    if (alike > c.alike) c.alike = alike, snprintf(c.name, sizeof c.name, "%.*s", MAXCOMLEN, of[i].pbi_comm);
  }
  compare(&c, "the programs of one user", c.programs, "kern.maxprocperuid");
  compare(&c, "all programs", n > 0 ? n : 0, "kern.maxproc");
  compare(&c, "all open files", number("kern.num_files"), "kern.maxfiles");
  return c;
}

static int full(struct crowd c) { return c.share >= FULL; }
static int one_kind(struct crowd c, unsigned most) { return most > 0 && c.alike * 2 >= most; }

static int is_kept(const char *file, const char *name) {
  char program[256] = "";
  FILE *in = fopen(file, "r");
  if (in == NULL) return errno != ENOENT; // unreadable: better not
  int words = fscanf(in, "%255s", program);
  fclose(in);
  return words != 1 || strncmp(program, name, MAXCOMLEN) == 0;
}

static int of_a_user(pid_t pid, struct proc_bsdinfo *p) {
  return pid > 1 && proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, p, sizeof *p) == sizeof *p && p->pbi_ruid >= 500;
}

// With `keep` given, what started them goes too, unless it is the program in that file.
static unsigned close_kind(const char *name, const char *keep) {
  static pid_t pids[1 << 15];
  unsigned closed = 0;
  int n = proc_listallpids(pids, sizeof pids);
  for (int i = 0; i < n; i++) {
    struct proc_bsdinfo p, parent;
    if (!of_a_user(pids[i], &p) || strncmp(p.pbi_comm, name, MAXCOMLEN) != 0) continue;
    if (keep != NULL && of_a_user(p.pbi_ppid, &parent) && !is_kept(keep, parent.pbi_comm)) kill(p.pbi_ppid, SIGKILL);
    if (kill(pids[i], SIGKILL) == 0) closed++;
  }
  return closed;
}

static int slow(struct window w) { return w.quick * 4 < w.seconds * 3; }
static int hung(struct window w) { return w.busy >= BUSY && w.swap >= SWAP && w.quick * 2 < w.seconds; }

static const char *shown(struct window w, struct crowd c) {
  static char text[200];
  snprintf(text, sizeof text, "busy %u%%, %u GB of swap, %u quick program starts in %u s, %u%% of %s, one user has %u programs, most of them %s (%u)",
           w.busy, w.swap, w.quick, w.seconds, c.share, c.of, c.programs, c.name, c.alike);
  return text;
}

// 1 the program runs with that text in its arguments, 0 it does not, -1 one of them could not be read.
static int keeps(const char *program, const char *text) {
  static pid_t pids[8192];
  static char args[1 << 20];
  int n = proc_listallpids(pids, sizeof pids);
  if (n <= 0) return -1;
  for (int i = 0; i < n; i++) {
    char path[PROC_PIDPATHINFO_MAXSIZE];
    if (proc_pidpath(pids[i], path, sizeof path) <= 0) continue;
    const char *name = strrchr(path, '/');
    if (name == NULL || strcmp(name + 1, program) != 0) continue;
    int mib[] = {CTL_KERN, KERN_PROCARGS2, pids[i]};
    size_t size = sizeof args;
    if (sysctl(mib, 3, args, &size, NULL, 0) != 0) {
      if (kill(pids[i], 0) != 0 && errno == ESRCH) continue;
      return -1;
    }
    if (memmem(args, size, text, strlen(text)) != NULL) return 1;
  }
  return 0;
}

// The same for the program and text in this file. Without the file nothing has to finish.
static int must_finish(const char *file) {
  char program[256], text[1024];
  FILE *in = fopen(file, "r");
  if (in == NULL) return errno == ENOENT ? 0 : -1;
  int words = fscanf(in, "%255s %1023[^\n]", program, text);
  fclose(in);
  return words == 2 ? keeps(program, text) : -1;
}

static const char *reason_to_stay(int running, int returns, double hours_since_restart) {
  if (running != 0) return running > 0 ? "a program that must finish runs" : "it is unknown whether a program that must finish runs";
  if (!returns) return "FileVault would keep it locked";
  if (hours_since_restart < APART_HOURS) return "it was restarted less than 12 hours ago";
  return NULL;
}

int main(int argc, char **argv) {
  pthread_t thread;
  int limit = argc == 2 ? atoi(argv[1]) : 0, sample = argc == 2 && strcmp(argv[1], "sample") == 0;
  if (limit <= 0 && !sample) {
    fprintf(stderr, "usage: hang-guard <minutes> | sample\n");
    return 2;
  }
  if (pthread_create(&thread, NULL, prober, NULL) != 0) return 1;
  go_first();
  if (sample) {
    struct window w = watch(10);
    struct crowd c = crowd();
    printf("%s: %s\n", shown(w, c), hung(w) ? "hung" : full(c) ? "full" : "not hung");
    return 0;
  }
  mkdir(STATE, 0755);
  char *const awake[] = {"/usr/bin/pmset", "-a", "disablesleep", "1", NULL};
  if (run(awake) != 0) say("could not switch off sleep with the lid closed");
  signal(SIGTERM, let_go_and_stop);
  signal(SIGUSR1, request_recover);
  pid_t audio = find(AUDIO);
  if (audio > 0) kill(audio, SIGCONT); // held by a guard that could not let go
  if (nobody_logged_in() && access(BT_MARK, F_OK) == 0) {
    pause_bt_until_login(); // reset any active scan; hold() catches respawn even after launchd throttle
  } else {
    unlink(BT_MARK);
    pid_t bt = find(BT);
    if (bt > 0) kill(bt, SIGCONT);
  }
  say("watching; restarts after %d hung minutes in a row", limit);
  int minutes = 0, offline_sec = 0, online_sec = 0, closed = 0;
  for (int i = 0; i < 15 && !online(); i++) sleep(1);
  if (online()) {
    start_tailscale(0);
  } else {
    say("no default route 15 s after boot: recovering Wi-Fi");
    start_rejoin();
  }
  const char *told = NULL; // why it was not restarted, as last written down
  for (;;) {
    audio = find(AUDIO);
    double used = seconds_used(audio);
    struct window w = watch_mode(60, &offline_sec, &online_sec);
    struct crowd c = crowd();
    used = seconds_used(audio) - used;
    if (loops(used, 60) && nobody_logged_in() && is_at(audio, AUDIO)) {
      say("audiomxd takes %.0f%% of a core with nobody logged in: slowed down", used * 100 / 60);
      atomic_store(&slowed, audio);
    }
    if (!hung(w) && !full(c)) {
      if (slow(w)) say("slow: %s", shown(w, c));
      if (closed) say("no longer full: %s", shown(w, c));
      minutes = closed = 0;
      told = NULL;
      continue;
    }
    if (++minutes == 1) say("%s: %s", full(c) ? "is full" : "hangs", shown(w, c));
    if (minutes < limit) continue;
    int running = must_finish(LIB "keep");
    const char *keep = running != 0 ? LIB "keep" : "/var/empty/nothing"; // nothing has to finish: anything may go
    if (full(c) && closed < CLOSINGS && one_kind(c, number("kern.maxprocperuid")) && !is_kept(keep, c.name)) {
      say("full for %d min (%s): closed %u of %s%s", minutes, shown(w, c), close_kind(c.name, closed ? keep : NULL), c.name,
          closed ? " and what started them" : "");
      closed++;
      continue;
    }
    struct stat last;
    double hours = stat(STATE "/restarted", &last) == 0 ? difftime(time(NULL), last.st_mtime) / 3600 : 1e9;
    const char *stays = reason_to_stay(running, access(LIB "returns", F_OK) == 0, hours);
    if (stays != NULL) {
      if (stays != told) say("HUNG for %d min (%s), NOT restarted: %s", minutes, shown(w, c), stays);
      told = stays;
      continue;
    }
    say("HUNG for %d min (%s): restarting", minutes, shown(w, c));
    int mark = open(STATE "/restarted", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (mark >= 0) (void)!write(mark, "\n", 1), close(mark);
    let_go();
    close_programs(SIGTERM);
    sleep(5);
    close_programs(SIGKILL);
    sleep(2);
    pthread_create(&thread, NULL, restarter, NULL);
    // For when shutdown cannot even start; once it has, launchd stops this program as well.
    for (int i = 0; i < 60; i++) sleep(1);
    say("shutdown did not start in 1 min: the kernel restarts it now");
    reboot(RB_AUTOBOOT); // still writes the disks out first
  }
}
