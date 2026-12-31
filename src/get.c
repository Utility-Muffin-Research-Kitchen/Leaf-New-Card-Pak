/* newcard-get URL FILE SIZE CERTIFICATES: adds to FILE until it has SIZE bytes.
 *
 * A program of its own because libcurl is the system's, and the engine is
 * static. It gets one file once: trying again, and looking whether it is the
 * right file, is the engine's (fetch.c). Says what went wrong on stdout. */
#include "nc.h"

#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int file;
static unsigned long long left, unsaved;
static bool too_much;
static int trouble; /* errno of a write */

static size_t take(char *data, size_t one, size_t n, void *unused) {
    (void)unused;
    n *= one;
    if (n > left) return too_much = true, 0;
    for (size_t done = 0; done < n;) {
        ssize_t w = write(file, data + done, n - done);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return trouble = w < 0 ? errno : ENOSPC, 0;
        done += (size_t)w;
    }
    left -= n;
    unsaved += n;
    if (unsaved >= 32 * MIB) { /* after a flat battery it goes on from here */
        unsaved = 0;
        if (fdatasync(file)) return trouble = errno, 0;
    }
    return n;
}

static int result(CURL *c, CURLcode r) {
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    if (too_much || r == CURLE_RANGE_ERROR || code == 416) return GET_WRONG;
    if (trouble) return trouble == ENOSPC ? GET_FULL : GET_WRITE;
    if (r == CURLE_OK) return GET_DONE;
    if (r == CURLE_PEER_FAILED_VERIFICATION || r == CURLE_SSL_CACERT_BADFILE) return GET_UNSAFE;
    if (r == CURLE_HTTP_RETURNED_ERROR && (code == 404 || code == 410 || code == 451)) return GET_GONE;
    return GET_NETWORK;
}

int main(int argc, char **argv) {
    struct stat st;
    if (argc != 5) return fprintf(stderr, "newcard-get URL FILE SIZE CERTIFICATES\n"), 2;
    file = open(argv[2], O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (file < 0 || fstat(file, &st)) return printf("%s: %s\n", argv[2], strerror(errno)), GET_WRITE;
    unsigned long long size = strtoull(argv[3], NULL, 10), have = (unsigned long long)st.st_size;
    if (have > size) return printf("%llu bytes there, of %llu\n", have, size), GET_WRONG;
    left = size - have;

    char why[CURL_ERROR_SIZE] = "";
    CURL *c = curl_global_init(CURL_GLOBAL_DEFAULT) ? NULL : curl_easy_init();
    if (!c) return printf("no libcurl\n"), 2;
    CURLcode r = CURLE_OK;
#define SET(option, value) if (r == CURLE_OK) r = curl_easy_setopt(c, option, value)
    SET(CURLOPT_URL, argv[1]);
    SET(CURLOPT_PROTOCOLS_STR, "https");
    SET(CURLOPT_REDIR_PROTOCOLS_STR, "https");
    SET(CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
    SET(CURLOPT_CAINFO, argv[4]); /* stock's libcurl looks for some where there are none */
    /* Stock's libcurl dies of HTTP/2, which GitHub offers: its nghttp2 is older than it needs */
    SET(CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);
    SET(CURLOPT_FOLLOWLOCATION, 1L);
    SET(CURLOPT_MAXREDIRS, 5L);
    SET(CURLOPT_FAILONERROR, 1L);
    SET(CURLOPT_USERAGENT, "NewCard");
    SET(CURLOPT_CONNECTTIMEOUT, 15L);
    SET(CURLOPT_LOW_SPEED_LIMIT, 1000L);
    SET(CURLOPT_LOW_SPEED_TIME, 20L);
    SET(CURLOPT_NOSIGNAL, 1L);
    SET(CURLOPT_ERRORBUFFER, why);
    SET(CURLOPT_WRITEFUNCTION, take);
    SET(CURLOPT_RESUME_FROM_LARGE, (curl_off_t)have);
    if (r != CURLE_OK) return printf("libcurl: %s\n", curl_easy_strerror(r)), 2;
    r = curl_easy_perform(c);
    int end = result(c, r);
    if (fsync(file) && end == GET_DONE) trouble = errno, end = GET_WRITE;
    if (end != GET_DONE) printf("%s\n", too_much ? "more than there should be" : trouble ? strerror(trouble) : why[0] ? why : curl_easy_strerror(r));
    curl_easy_cleanup(c);
    return end;
}
