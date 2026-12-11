/* Command-line configuration and validation. */
#define _GNU_SOURCE
#include "config.h"

#include <getopt.h>
#include <stdio.h>
#include <string.h>

#include "url.h"
#include "util.h"
#include "tls.h"

/* Defaults match the CAICT app and the OpenWrt package configuration. */
#define DEFAULT_CONTROL_URL "https://dlcv2.cnspeedtest.cn:8443"
#define DEFAULT_CA_FILE "/etc/ssl/certs/ca-certificates.crt"

/* Fills defaults for every option. */
void config_init(config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->backend, sizeof(cfg->backend), "global");
    snprintf(cfg->state_path, sizeof(cfg->state_path), "/tmp/speedtest/state.json");
    snprintf(cfg->log_path, sizeof(cfg->log_path), "/tmp/speedtest/run.log");
    snprintf(cfg->control_url, sizeof(cfg->control_url), "%s", DEFAULT_CONTROL_URL);
    snprintf(cfg->ca_file, sizeof(cfg->ca_file), "%s", DEFAULT_CA_FILE);
    snprintf(cfg->ping_mode, sizeof(cfg->ping_mode), "http");
    cfg->duration_s = 10;
    cfg->threads = 0;
    cfg->bandwidth = 500;
    cfg->fallback = 3;
    cfg->no_download = false;
    cfg->no_upload = false;
    cfg->verbose = false;
}

/* Prints the command-line help. */
void config_usage(FILE *out, const char *prog)
{
    fprintf(out,
        "Usage: %s [options]\n"
        "\n"
        "CAICT speed test backend for OpenWrt.\n"
        "\n"
        "  --backend NAME       Backend to run (default: global)\n"
        "  --state PATH         State JSON path (default: /tmp/speedtest/state.json)\n"
        "  --log PATH           Log path, empty for stderr\n"
        "  --control-url URL    Control plane base URL\n"
        "  --ca-file PATH       CA bundle for TLS verification\n"
        "  --device ID          Fixed device identifier (TS + 16 hex)\n"
        "  --province NAME      Province filter\n"
        "  --city NAME          City filter\n"
        "  --operator NAME      Operator filter (电信/联通/移动/...)\n"
        "  --keyword TEXT       Server search keyword\n"
        "  --server ID          Pick a specific CAICT hostid\n"
        "  --custom-url URL     Use one node, host:port or URL\n"
        "  --ping-mode MODE     http or tcp (default: http)\n"
        "  --duration SECONDS   Measurement window per direction (default: 10)\n"
        "  --threads N          Worker limit, 0 = auto (default: 0)\n"
        "  --bandwidth MBPS     dovalid bandwidth hint (default: 500)\n"
        "  --fallback N         Servers to try by latency (default: 3)\n"
        "  --no-download        Skip the download phase\n"
        "  --no-upload          Skip the upload phase\n"
        "  --verbose            Verbose logging\n"
        "  -h, --help           Show this help\n"
        "  -V, --version        Show the version\n",
        prog);
}

/* Copies a bounded option value and reports overflow. */
static int copy_opt(char *dst, size_t dstlen, const char *value,
                    const char *name, char *err, size_t errlen)
{
    if (strlen(value) >= dstlen) {
        snprintf(err, errlen, "%s is too long", name);
        return CONFIG_ERROR;
    }
    snprintf(dst, dstlen, "%s", value);
    return CONFIG_OK;
}

/* Parses options, validates ranges and normalizes URLs. */
int config_parse(config_t *cfg, int argc, char **argv, char *err, size_t errlen)
{
    enum {
        OPT_BACKEND = 1000,
        OPT_STATE,
        OPT_LOG,
        OPT_CONTROL_URL,
        OPT_CA_FILE,
        OPT_DEVICE,
        OPT_PROVINCE,
        OPT_CITY,
        OPT_OPERATOR,
        OPT_KEYWORD,
        OPT_SERVER,
        OPT_CUSTOM_URL,
        OPT_PING_MODE,
        OPT_DURATION,
        OPT_THREADS,
        OPT_BANDWIDTH,
        OPT_FALLBACK,
        OPT_NO_DOWNLOAD,
        OPT_NO_UPLOAD,
        OPT_VERBOSE,
    };
    static const struct option options[] = {
        { "backend",     required_argument, NULL, OPT_BACKEND },
        { "state",       required_argument, NULL, OPT_STATE },
        { "log",         required_argument, NULL, OPT_LOG },
        { "control-url", required_argument, NULL, OPT_CONTROL_URL },
        { "ca-file",     required_argument, NULL, OPT_CA_FILE },
        { "device",      required_argument, NULL, OPT_DEVICE },
        { "province",    required_argument, NULL, OPT_PROVINCE },
        { "city",        required_argument, NULL, OPT_CITY },
        { "operator",    required_argument, NULL, OPT_OPERATOR },
        { "keyword",     required_argument, NULL, OPT_KEYWORD },
        { "server",      required_argument, NULL, OPT_SERVER },
        { "custom-url",  required_argument, NULL, OPT_CUSTOM_URL },
        { "ping-mode",   required_argument, NULL, OPT_PING_MODE },
        { "duration",    required_argument, NULL, OPT_DURATION },
        { "threads",     required_argument, NULL, OPT_THREADS },
        { "bandwidth",   required_argument, NULL, OPT_BANDWIDTH },
        { "fallback",    required_argument, NULL, OPT_FALLBACK },
        { "no-download", no_argument,       NULL, OPT_NO_DOWNLOAD },
        { "no-upload",   no_argument,       NULL, OPT_NO_UPLOAD },
        { "verbose",     no_argument,       NULL, OPT_VERBOSE },
        { "help",        no_argument,       NULL, 'h' },
        { "version",     no_argument,       NULL, 'V' },
        { NULL, 0, NULL, 0 },
    };

    opterr = 0;
    for (;;) {
        int c = getopt_long(argc, argv, "hV", options, NULL);
        if (c == -1)
            break;
        switch (c) {
        case OPT_BACKEND:
            if (copy_opt(cfg->backend, sizeof(cfg->backend), optarg,
                         "backend", err, errlen) != CONFIG_OK)
                return CONFIG_ERROR;
            break;
        case OPT_STATE:
            if (copy_opt(cfg->state_path, sizeof(cfg->state_path), optarg,
                         "state path", err, errlen) != CONFIG_OK)
                return CONFIG_ERROR;
            break;
        case OPT_LOG:
            if (copy_opt(cfg->log_path, sizeof(cfg->log_path), optarg,
                         "log path", err, errlen) != CONFIG_OK)
                return CONFIG_ERROR;
            break;
        case OPT_CONTROL_URL:
            if (copy_opt(cfg->control_url, sizeof(cfg->control_url), optarg,
                         "control URL", err, errlen) != CONFIG_OK)
                return CONFIG_ERROR;
            break;
        case OPT_CA_FILE:
            if (copy_opt(cfg->ca_file, sizeof(cfg->ca_file), optarg,
                         "CA file", err, errlen) != CONFIG_OK)
                return CONFIG_ERROR;
            break;
        case OPT_DEVICE:
            if (copy_opt(cfg->device_id, sizeof(cfg->device_id), optarg,
                         "device ID", err, errlen) != CONFIG_OK)
                return CONFIG_ERROR;
            break;
        case OPT_PROVINCE:
            if (copy_opt(cfg->province, sizeof(cfg->province), optarg,
                         "province", err, errlen) != CONFIG_OK)
                return CONFIG_ERROR;
            break;
        case OPT_CITY:
            if (copy_opt(cfg->city, sizeof(cfg->city), optarg,
                         "city", err, errlen) != CONFIG_OK)
                return CONFIG_ERROR;
            break;
        case OPT_OPERATOR:
            if (copy_opt(cfg->operator, sizeof(cfg->operator), optarg,
                         "operator", err, errlen) != CONFIG_OK)
                return CONFIG_ERROR;
            break;
        case OPT_KEYWORD:
            if (copy_opt(cfg->keyword, sizeof(cfg->keyword), optarg,
                         "keyword", err, errlen) != CONFIG_OK)
                return CONFIG_ERROR;
            break;
        case OPT_SERVER:
            if (copy_opt(cfg->server_id, sizeof(cfg->server_id), optarg,
                         "server ID", err, errlen) != CONFIG_OK)
                return CONFIG_ERROR;
            break;
        case OPT_CUSTOM_URL:
            if (copy_opt(cfg->custom_url, sizeof(cfg->custom_url), optarg,
                         "custom URL", err, errlen) != CONFIG_OK)
                return CONFIG_ERROR;
            break;
        case OPT_PING_MODE:
            if (strcmp(optarg, "http") != 0 && strcmp(optarg, "tcp") != 0) {
                snprintf(err, errlen, "ping mode must be http or tcp");
                return CONFIG_ERROR;
            }
            snprintf(cfg->ping_mode, sizeof(cfg->ping_mode), "%s", optarg);
            break;
        case OPT_DURATION:
            if (st_parse_int(optarg, &cfg->duration_s) != 0) {
                snprintf(err, errlen, "invalid duration");
                return CONFIG_ERROR;
            }
            break;
        case OPT_THREADS:
            if (st_parse_int(optarg, &cfg->threads) != 0) {
                snprintf(err, errlen, "invalid thread count");
                return CONFIG_ERROR;
            }
            break;
        case OPT_BANDWIDTH:
            if (st_parse_int(optarg, &cfg->bandwidth) != 0) {
                snprintf(err, errlen, "invalid bandwidth");
                return CONFIG_ERROR;
            }
            break;
        case OPT_FALLBACK:
            if (st_parse_int(optarg, &cfg->fallback) != 0) {
                snprintf(err, errlen, "invalid fallback count");
                return CONFIG_ERROR;
            }
            break;
        case OPT_NO_DOWNLOAD:
            cfg->no_download = true;
            break;
        case OPT_NO_UPLOAD:
            cfg->no_upload = true;
            break;
        case OPT_VERBOSE:
            cfg->verbose = true;
            break;
        case 'h':
            config_usage(stdout, argv[0]);
            return CONFIG_HELP;
        case 'V':
            printf("speedtestd 0.1.0\n");
            return CONFIG_VERSION;
        case '?':
            snprintf(err, errlen, "unknown option %s", argv[optind - 1]);
            return CONFIG_ERROR;
        default:
            snprintf(err, errlen, "invalid option");
            return CONFIG_ERROR;
        }
    }
    if (optind < argc) {
        snprintf(err, errlen, "unexpected argument %s", argv[optind]);
        return CONFIG_ERROR;
    }

    /* Validate ranges and reject unsupported backends. */
    if (strcmp(cfg->backend, "global") != 0) {
        snprintf(err, errlen, "unsupported backend '%s' (only global is implemented)",
                 cfg->backend);
        return CONFIG_ERROR;
    }
    if (cfg->duration_s < 1 || cfg->duration_s > 120) {
        snprintf(err, errlen, "duration must be between 1 and 120 seconds");
        return CONFIG_ERROR;
    }
    if (cfg->threads < 0 || cfg->threads > 64) {
        snprintf(err, errlen, "threads must be between 0 and 64");
        return CONFIG_ERROR;
    }
    if (cfg->bandwidth < 1 || cfg->bandwidth > 10000) {
        snprintf(err, errlen, "bandwidth must be between 1 and 10000 Mbps");
        return CONFIG_ERROR;
    }
    if (cfg->fallback < 1 || cfg->fallback > 10) {
        snprintf(err, errlen, "fallback must be between 1 and 10");
        return CONFIG_ERROR;
    }
    if (cfg->state_path[0] == '\0') {
        snprintf(err, errlen, "state path must not be empty");
        return CONFIG_ERROR;
    }

    /* Normalize the control base and the optional custom node URL. */
    url_t u;
    if (!url_parse(cfg->control_url, &u, err, errlen))
        return CONFIG_ERROR;
    if (cfg->custom_url[0] == '\0' && strcmp(u.scheme, "https") == 0 &&
        !tls_available()) {
        snprintf(err, errlen,
                 "control URL uses https but this build has no TLS support");
        return CONFIG_ERROR;
    }
    char normalized[256];
    if (!url_normalize_base(cfg->control_url, normalized, sizeof(normalized),
                            err, errlen))
        return CONFIG_ERROR;
    snprintf(cfg->control_url, sizeof(cfg->control_url), "%s", normalized);

    if (cfg->custom_url[0] != '\0') {
        char raw[600];
        if (strstr(cfg->custom_url, "://") == NULL)
            snprintf(raw, sizeof(raw), "http://%s", cfg->custom_url);
        else
            snprintf(raw, sizeof(raw), "%s", cfg->custom_url);
        if (!url_parse(raw, &u, err, errlen))
            return CONFIG_ERROR;
        if (!url_build(u.scheme, u.host, u.port, "", cfg->custom_url,
                       sizeof(cfg->custom_url))) {
            snprintf(err, errlen, "invalid custom URL");
            return CONFIG_ERROR;
        }
    }
    return CONFIG_OK;
}