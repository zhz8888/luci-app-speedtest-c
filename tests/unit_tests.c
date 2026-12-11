/* Unit tests for the pure, parsing and state helper layers. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "caict.h"
#include "http.h"
#include "json.h"
#include "md5.h"
#include "state.h"
#include "stats.h"
#include "url.h"
#include "util.h"

static int failures;

/* Small assertion helper: prints file:line and counts failures. */
#define CHECK(cond, ...) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
        fprintf(stderr, __VA_ARGS__); \
        fputc('\n', stderr); \
        failures++; \
    } \
} while (0)

/* Compares strings and reports the expected and actual values. */
static void check_str(const char *got, const char *want, const char *what)
{
    if (got == NULL || strcmp(got, want) != 0)
        CHECK(0, "%s: got %s, want %s", what, got != NULL ? got : "(null)", want);
}

/* Checks the three RFC 1321 reference vectors. */
static void test_md5(void)
{
    char out[33];
    md5_hex("", 0, out);
    check_str(out, "d41d8cd98f00b204e9800998ecf8427e", "md5 empty");
    md5_hex("abc", 3, out);
    check_str(out, "900150983cd24fb0d6963f7d28e17f72", "md5 abc");
    const char *fox = "The quick brown fox jumps over the lazy dog";
    md5_hex(fox, strlen(fox), out);
    check_str(out, "9e107d9d372bb6826bd81d3542a419d6", "md5 fox");
}

/* Pins the token vector shared with the Go reference client. */
static void test_token(void)
{
    /* Pinned by the Go reference (caict.ComputeToken). */
    char token[33];
    caict_compute_token("iphone", "TS0123456789" "ABCDEF", "1700000000", 500, token);
    check_str(token, "d70ffad3a2a8c761f2a2d055de1fdbf4", "token vector");
}

/* Exercises URL parsing, validation, normalization and escaping. */
static void test_url(void)
{
    url_t u;
    char err[160];
    CHECK(url_parse("https://dlcv2.cnspeedtest.cn:8443", &u, err, sizeof(err)),
          "parse base: %s", err);
    check_str(u.scheme, "https", "scheme");
    check_str(u.host, "dlcv2.cnspeedtest.cn", "host");
    check_str(u.port, "8443", "port");
    check_str(u.path, "/", "path");

    CHECK(url_parse("http://127.0.0.1:8080/speed/dovalid?key=&flag=true", &u,
                    err, sizeof(err)), "parse node url: %s", err);
    check_str(u.path, "/speed/dovalid?key=&flag=true", "path+query");

    CHECK(url_parse("http://[::1]:9000/x", &u, err, sizeof(err)),
          "parse v6: %s", err);
    check_str(u.host, "::1", "v6 host");
    check_str(u.port, "9000", "v6 port");

    CHECK(url_parse("http://example.com/path#frag", &u, err, sizeof(err)),
          "parse fragment: %s", err);
    check_str(u.path, "/path", "fragment stripped");

    CHECK(!url_parse("http://user@host/x", &u, err, sizeof(err)), "reject userinfo");
    CHECK(!url_parse("http://host:0/x", &u, err, sizeof(err)), "reject port 0");
    CHECK(!url_parse("http://host:70000/x", &u, err, sizeof(err)), "reject port 70000");
    CHECK(!url_parse("http://bad_host/x", &u, err, sizeof(err)), "reject underscore");
    CHECK(!url_parse("ftp://host/x", &u, err, sizeof(err)), "reject ftp");

    char base[256];
    CHECK(url_normalize_base("https://host:8443/dataServer/x?y=1", base,
                             sizeof(base), err, sizeof(err)),
          "normalize: %s", err);
    check_str(base, "https://host:8443", "normalized base");

    sbuf_t b;
    sbuf_init(&b);
    url_encode_append(&b, "a b&c/d");
    check_str(b.data, "a+b%26c%2Fd", "urlencode");
    sbuf_free(&b);
}

/* Parses arrays and unicode escapes; rejects malformed input. */
static void test_json(void)
{
    const char *text = "[{\"hostid\":1,\"hostname\":\"node\",\"city\":\"北京\"},"
                       "{\"hostid\":2,\"port\":\"8080\"}]";
    json_value *root = json_parse(text, strlen(text));
    CHECK(root != NULL, "json array parse");
    CHECK(root != NULL && json_type_of(root) == JSON_ARRAY, "json is array");
    CHECK(json_array_len(root) == 2, "array length");
    const json_value *first = json_array_get(root, 0);
    char buf[64];
    CHECK(json_field_text(first, "hostid", buf, sizeof(buf)), "hostid field");
    check_str(buf, "1", "hostid text");
    CHECK(json_field_text(first, "city", buf, sizeof(buf)), "city field");
    check_str(buf, "北京", "city text");
    const json_value *second = json_array_get(root, 1);
    CHECK(json_field_text(second, "port", buf, sizeof(buf)), "port field");
    check_str(buf, "8080", "port text");
    json_free(root);

    const char *unicode = "{\"s\":\"\\u4e2d\\u6587\"}";
    root = json_parse(unicode, strlen(unicode));
    CHECK(root != NULL, "unicode parse");
    CHECK(json_field_text(root, "s", buf, sizeof(buf)), "unicode field");
    check_str(buf, "中文", "unicode value");
    json_free(root);

    const char *bad = "{\"a\":}";
    CHECK(json_parse(bad, strlen(bad)) == NULL, "reject malformed json");
}

/* Verifies window convergence and the stability signal. */
static void test_welford(void)
{
    welford_t w;
    welford_init(&w, 5.0, 0.05);
    CHECK(w.cap == 100, "welford window");
    bool stable = false;
    for (int i = 0; i < 300; i++) {
        if (welford_update(&w, 100.0, 100.0))
            stable = true;
    }
    CHECK(stable, "welford stability triggers");
    double ewma = welford_ewma(&w);
    CHECK(ewma > 99.0 && ewma <= 100.0, "ewma converges: %.3f", ewma);
    welford_free(&w);
}

/* Checks mean/min/max/jitter and loss accounting. */
static void test_ping_stats(void)
{
    ping_stats_t s;
    ping_stats_init(&s);
    ping_stats_add(&s, 10.0);
    ping_stats_add(&s, 20.0);
    ping_stats_add(&s, 30.0);
    double avg, min, max, jitter, loss;
    ping_stats_summary(&s, &avg, &min, &max, &jitter, &loss);
    CHECK(avg == 20.0, "ping avg %.2f", avg);
    CHECK(min == 10.0 && max == 30.0, "ping min/max");
    CHECK(jitter == 10.0, "ping jitter %.2f", jitter);
    CHECK(loss == 0.0, "ping loss");
    ping_stats_free(&s);

    ping_stats_init(&s);
    ping_stats_add(&s, 5.0);
    ping_stats_fail(&s);
    ping_stats_summary(&s, &avg, &min, &max, &jitter, &loss);
    CHECK(loss == 50.0, "ping loss with failure: %.1f", loss);
    ping_stats_free(&s);
}

/* Writes and re-parses a state file. */
static void test_state(void)
{
    char dir[] = "/tmp/speedtest-test-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    char path[256];
    snprintf(path, sizeof(path), "%s/state.json", dir);

    state_t st;
    state_init(&st, "global");
    state_set_phase(&st, "DOWNLOAD");
    snprintf(st.isp, sizeof(st.isp), "电信");
    snprintf(st.ip, sizeof(st.ip), "192.0.2.1");
    st.download_mbps = 123.45;
    st.progress = 0.5;
    char err[160];
    CHECK(state_write(path, &st, err, sizeof(err)), "state write: %s", err);

    FILE *f = fopen(path, "rb");
    CHECK(f != NULL, "state file exists");
    char data[1024];
    size_t n = f != NULL ? fread(data, 1, sizeof(data) - 1, f) : 0;
    if (f != NULL)
        fclose(f);
    data[n] = '\0';
    json_value *root = json_parse(data, n);
    CHECK(root != NULL, "state json parses");
    char buf[64];
    CHECK(json_field_text(root, "phase", buf, sizeof(buf)), "phase field");
    check_str(buf, "DOWNLOAD", "phase");
    CHECK(json_field_text(root, "isp", buf, sizeof(buf)), "isp field");
    check_str(buf, "电信", "isp value");
    json_free(root);

    unlink(path);
    rmdir(dir);
}

/* Checks that cancellation is observed before starting a connection. */
static void test_http_cancel(void)
{
    url_t u;
    char err[160];
    CHECK(url_parse("http://127.0.0.1:1", &u, err, sizeof(err)),
          "parse connection URL: %s", err);
    snprintf(u.host, sizeof(u.host), "%s", "bad..host");
    _Atomic bool stop = true;
    http_conn_t conn;
    http_conn_init(&conn);
    int rc = http_connect(&conn, &u, 100, 100, NULL, &stop,
                          err, sizeof(err));
    http_conn_close(&conn);
    CHECK(rc == HTTP_ERR_CANCELED,
          "pre-cancelled connect returned %d, expected %d", rc,
          HTTP_ERR_CANCELED);
}

/* Checks dirname and host validation helpers. */
static void test_paths(void)
{
    char *dir = path_dirname("/tmp/speedtest/state.json");
    check_str(dir, "/tmp/speedtest", "dirname");
    free(dir);
    CHECK(url_valid_host("example.com"), "valid host");
    CHECK(url_valid_host("127.0.0.1"), "valid ipv4");
    CHECK(url_valid_host("::1"), "valid ipv6");
    CHECK(!url_valid_host("-bad.com"), "invalid host");
}

/* Runs all test groups and returns non-zero on failures. */
int main(void)
{
    test_md5();
    test_token();
    test_url();
    test_json();
    test_welford();
    test_ping_stats();
    test_state();
    test_http_cancel();
    test_paths();
    if (failures != 0) {
        fprintf(stderr, "%d test(s) failed\n", failures);
        return 1;
    }
    printf("all unit tests passed\n");
    return 0;
}