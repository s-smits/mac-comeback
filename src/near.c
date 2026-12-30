// Reaches the SSH of a Mac that has lost its Wi-Fi network, straight from radio to radio on 5 GHz, the way
// AirDrop does. It needs no router and no login at the screen. SSH itself still asks for the key or password.
//
//   near serve NAME          on every Mac: offers its SSH as NAME while the Mac has no address of its own
//   near serve NAME always   the same at any time, to try the link out
//   near connect NAME        on another Mac nearby, as the ProxyCommand of SSH
#include <Network/Network.h>
#include <arpa/inet.h>
#include <dispatch/dispatch.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/route.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#define SERVICE "_mac-comeback._tcp"
enum { OFFLINE_FIRST = 10, FIND_WITHIN = 15 };

static void say(const char *what, const char *more) {
  char at[32];
  time_t now = time(NULL);
  strftime(at, sizeof at, "%F %T", localtime(&now));
  fprintf(stderr, "%s near: %s%s\n", at, what, more ? more : "");
}

static void failed(const char *what, nw_error_t error) {
  char code[32];
  snprintf(code, sizeof code, ", error %d", error ? nw_error_get_error_code(error) : 0);
  say(what, code);
}

static size_t sa_step(const struct sockaddr *sa) {
  return sa->sa_len > 0 ? (1 + ((sa->sa_len - 1) | (sizeof(uint32_t) - 1))) : sizeof(uint32_t);
}

// Requires an IPv4 default gateway route (0.0.0.0/0) so point-to-point cables do not suppress radio recovery.
static bool has_default_route(void) {
  int mib[] = {CTL_NET, PF_ROUTE, 0, AF_INET, NET_RT_DUMP, 0};
  size_t need = 0;
  if (sysctl(mib, 6, NULL, &need, NULL, 0) != 0 || need == 0) return false;
  char *buf = malloc(need);
  if (buf == NULL) return false;
  bool found = false;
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
          found = true;
          break;
        }
      }
      p += rtm->rtm_msglen;
    }
  }
  free(buf);
  return found;
}

static bool online(void) {
  struct ifaddrs *all, *one;
  bool found = false;
  if (getifaddrs(&all) != 0) return true;
  for (one = all; one; one = one->ifa_next) {
    if (!one->ifa_addr || one->ifa_addr->sa_family != AF_INET || strncmp(one->ifa_name, "en", 2) != 0) continue;
    uint32_t address = ntohl(((struct sockaddr_in *)(void *)one->ifa_addr)->sin_addr.s_addr);
    if ((address >> 16) != 0xA9FE) found = true;  // 169.254 is what a Mac gives itself without a network
  }
  freeifaddrs(all);
  return found && has_default_route();
}

static nw_parameters_t radio(void) {
  nw_parameters_t with = nw_parameters_create_secure_tcp(NW_PARAMETERS_DISABLE_PROTOCOL, ^(nw_protocol_options_t tcp) {
    nw_tcp_options_set_no_delay(tcp, true);
    nw_tcp_options_set_enable_keepalive(tcp, true);
    nw_tcp_options_set_keepalive_idle_time(tcp, 15);
  });
  nw_parameters_set_include_peer_to_peer(with, true);
  return with;
}

// Passes everything from one side to the other and ends both when either one ends.
static void pump(nw_connection_t from, nw_connection_t to) {
  nw_connection_receive(from, 1, 65536, ^(dispatch_data_t data, nw_content_context_t context, bool complete, nw_error_t error) {
    bool last = error || (complete && (!context || nw_content_context_get_is_final(context)));
    if (!data) {
      if (last) {
        nw_connection_cancel(from);
        nw_connection_cancel(to);
      } else {
        pump(from, to);
      }
      return;
    }
    nw_connection_send(to, data, NW_CONNECTION_DEFAULT_STREAM_CONTEXT, false, ^(nw_error_t broken) {
      if (broken || last) {
        nw_connection_cancel(from);
        nw_connection_cancel(to);
      } else {
        pump(from, to);
      }
    });
  });
}

static void accepted(nw_connection_t caller) {
  nw_endpoint_t ssh = nw_endpoint_create_host("127.0.0.1", "22");
  nw_parameters_t plain = nw_parameters_create_secure_tcp(NW_PARAMETERS_DISABLE_PROTOCOL, NW_PARAMETERS_DEFAULT_CONFIGURATION);
  nw_connection_t own = nw_connection_create(ssh, plain);
  nw_release(ssh);
  nw_release(plain);
  nw_retain(caller);
  say("somebody connects to SSH", NULL);
  nw_connection_set_queue(caller, dispatch_get_main_queue());
  nw_connection_set_queue(own, dispatch_get_main_queue());
  nw_connection_set_state_changed_handler(caller, ^(nw_connection_state_t state, nw_error_t error) {
    if (state == nw_connection_state_ready) nw_connection_start(own);
    if (state == nw_connection_state_failed) {
      failed("the caller is gone", error);
      nw_connection_cancel(caller);
      nw_connection_cancel(own);
    }
    if (state == nw_connection_state_cancelled) nw_release(caller);
  });
  nw_connection_set_state_changed_handler(own, ^(nw_connection_state_t state, nw_error_t error) {
    if (state == nw_connection_state_ready) {
      pump(caller, own);
      pump(own, caller);
    }
    if (state == nw_connection_state_failed || state == nw_connection_state_waiting) {
      failed("the SSH of this Mac does not answer", error);
      nw_connection_cancel(own);
      nw_connection_cancel(caller);
    }
    if (state == nw_connection_state_cancelled) nw_release(own);
  });
  nw_connection_start(caller);
}

static void serve(const char *name, bool always) {
  if (!always) {
    for (int without = 0; without < OFFLINE_FIRST; sleep(1)) without = online() ? 0 : without + 1;
  }
  nw_listener_t listener = nw_listener_create(radio());
  nw_listener_set_queue(listener, dispatch_get_main_queue());
  nw_listener_set_advertise_descriptor(listener, nw_advertise_descriptor_create_bonjour_service(name, SERVICE, NULL));
  nw_listener_set_new_connection_handler(listener, ^(nw_connection_t caller) { accepted(caller); });
  nw_listener_set_state_changed_handler(listener, ^(nw_listener_state_t state, nw_error_t error) {
    if (state == nw_listener_state_ready) say("offers its SSH from radio to radio as ", name);
    if (state == nw_listener_state_waiting) failed("waits for the radio", error);
    if (state == nw_listener_state_failed) {
      failed("cannot offer its SSH", error);
      exit(1);  // launchd starts it again
    }
  });
  nw_listener_start(listener);
  if (always) dispatch_main();
  dispatch_source_t look = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
  __block int back = 0;
  dispatch_source_set_timer(look, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), NSEC_PER_SEC, NSEC_PER_SEC / 10);
  dispatch_source_set_event_handler(look, ^{
    back = online() ? back + 1 : 0;
    if (back < 120) return;  // long enough for the other Mac to finish what it does over this link
    say("the normal network is back, stops", NULL);
    exit(0);
  });
  dispatch_resume(look);
  dispatch_main();
}

static void from_stdin(nw_connection_t to) {
  dispatch_read(STDIN_FILENO, 65536, dispatch_get_main_queue(), ^(dispatch_data_t data, int error) {
    if (error || dispatch_data_get_size(data) == 0) exit(0);
    nw_connection_send(to, data, NW_CONNECTION_DEFAULT_STREAM_CONTEXT, false, ^(nw_error_t broken) {
      if (broken) exit(1);
      from_stdin(to);
    });
  });
}

static void to_stdout(nw_connection_t from) {
  nw_connection_receive(from, 1, 65536, ^(dispatch_data_t data, nw_content_context_t context, bool complete, nw_error_t error) {
    if (data) {
      dispatch_data_apply(data, ^bool(dispatch_data_t part, size_t offset, const void *bytes, size_t size) {
        (void)part;
        (void)offset;
        for (size_t done = 0; done < size;) {
          ssize_t n = write(STDOUT_FILENO, (const char *)bytes + done, size - done);
          if (n <= 0) exit(1);
          done += (size_t)n;
        }
        return true;
      });
    }
    if (error || (complete && (!context || nw_content_context_get_is_final(context)))) exit(0);
    to_stdout(from);
  });
}

static void connect_to(nw_endpoint_t there, nw_interface_t over) {
  nw_parameters_t with = radio();
  nw_parameters_require_interface(with, over);
  nw_connection_t link = nw_connection_create(there, with);
  nw_connection_set_queue(link, dispatch_get_main_queue());
  nw_connection_set_state_changed_handler(link, ^(nw_connection_state_t state, nw_error_t error) {
    if (state == nw_connection_state_ready) {
      say("connected over ", nw_interface_get_name(over));
      from_stdin(link);
      to_stdout(link);
    }
    if (state == nw_connection_state_waiting) failed("waits for the other Mac", error);
    if (state == nw_connection_state_failed) {
      failed("no connection", error);
      exit(1);
    }
  });
  nw_connection_start(link);
}

static void find(const char *wanted) {
  nw_browser_t browser = nw_browser_create(nw_browse_descriptor_create_bonjour_service(SERVICE, NULL), radio());
  __block bool found = false;
  nw_browser_set_queue(browser, dispatch_get_main_queue());
  nw_browser_set_state_changed_handler(browser, ^(nw_browser_state_t state, nw_error_t error) {
    if (state == nw_browser_state_waiting || state == nw_browser_state_failed) failed("cannot look around", error);
  });
  nw_browser_set_browse_results_changed_handler(browser, ^(nw_browse_result_t was, nw_browse_result_t now, bool complete) {
    (void)was;
    (void)complete;
    if (!now || found) return;
    nw_endpoint_t there = nw_browse_result_copy_endpoint(now);
    const char *name = nw_endpoint_get_bonjour_service_name(there);
    nw_browse_result_enumerate_interfaces(now, ^bool(nw_interface_t over) {
      const char *by = nw_interface_get_name(over);
      if (strcmp(name, wanted) == 0 && strncmp(by, "en", 2) != 0 && strncmp(by, "lo", 2) != 0) {
        found = true;
        connect_to(there, over);
        return false;
      }
      return true;
    });
  });
  nw_browser_start(browser);
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, FIND_WITHIN * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    if (!found) {
      say("not within reach: ", wanted);
      exit(1);
    }
  });
  dispatch_main();
}

int main(int count, char **words) {
  bool always = count == 4 && strcmp(words[3], "always") == 0;
  if ((count == 3 || always) && strcmp(words[1], "serve") == 0) serve(words[2], always);
  if (count == 3 && strcmp(words[1], "connect") == 0) find(words[2]);
  fprintf(stderr, "usage: near serve NAME [always] | near connect NAME\n");
  return 2;
}
