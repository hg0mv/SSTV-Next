/* tls.c - TLS client for FTPS (see tls.h): OpenSSL on Linux, SChannel on Windows */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tls.h"

#ifndef _WIN32
/* ------------------------------------------------------------ OpenSSL */
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>

/* an address written as numbers: no SNI, and the certificate is checked for the address */
static int is_ip(const char *h)
{
    if (strchr(h, ':')) return 1;                                   /* IPv6 */
    for (const char *p = h; *p; p++) if (!(*p == '.' || (*p >= '0' && *p <= '9'))) return 0;
    return h[0] != 0;
}

struct tls {
    SSL *ssl;
    tls *parent;                         /* a data connection: the control connection it continues */
    SSL_SESSION *next;                   /* the control connection: the session the next data connection resumes */
    char ver[16];
};
static SSL_CTX *ctx;

tls *tls_open(intptr_t s, const char *host, int verify, tls *reuse, char *err, size_t n)
{
    if (!ctx) {
        ctx = SSL_CTX_new(TLS_client_method());
        if (!ctx) { snprintf(err, n, "TLS is not available (OpenSSL)"); return NULL; }
        SSL_CTX_set_default_verify_paths(ctx);
        SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_CLIENT);
    }
    tls *t = calloc(1, sizeof *t);
    if (!t || !(t->ssl = SSL_new(ctx))) { free(t); snprintf(err, n, "TLS: out of memory"); return NULL; }
    SSL_set_fd(t->ssl, (int)s);
    int ip = is_ip(host);
    if (!ip) SSL_set_tlsext_host_name(t->ssl, host);
    if (verify) {
        SSL_set_verify(t->ssl, SSL_VERIFY_PEER, NULL);
        if (ip) X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(t->ssl), host);
        else SSL_set1_host(t->ssl, host);
    } else SSL_set_verify(t->ssl, SSL_VERIFY_NONE, NULL);
    if (reuse) {                                                    /* the data connection continues the control session */
        /* TLS 1.3 servers may take a session ticket only once: every data connection
           leaves a fresh one (tls_close) for the next */
        SSL_SESSION *se = reuse->next ? reuse->next : SSL_get1_session(reuse->ssl);
        if (reuse->next) SSL_SESSION_up_ref(se);
        if (se) { SSL_set_session(t->ssl, se); SSL_SESSION_free(se); }
        t->parent = reuse;
    }
    ERR_clear_error();
    int r = SSL_connect(t->ssl);
    if (r != 1) {
        long v = SSL_get_verify_result(t->ssl);
        unsigned long e = ERR_get_error();
        const char *why = e ? ERR_reason_error_string(e) : NULL;
        if (verify && v != X509_V_OK) snprintf(err, n, "certificate check failed: %s", X509_verify_cert_error_string(v));
        else if (why) snprintf(err, n, "TLS handshake failed: %s", why);
        else snprintf(err, n, "TLS handshake failed (connection closed or timed out)");
        ERR_clear_error();
        SSL_free(t->ssl); free(t);
        return NULL;
    }
    const char *v = SSL_get_version(t->ssl);                       /* "TLSv1.3" */
    if (!strncmp(v, "TLSv", 4)) snprintf(t->ver, sizeof t->ver, "TLS %s", v + 4);
    else snprintf(t->ver, sizeof t->ver, "%s", v);
    return t;
}

int tls_send(tls *t, const void *p, int n)
{
    int k = SSL_write(t->ssl, p, n);
    if (k <= 0) ERR_clear_error();
    return k;
}

int tls_recv(tls *t, void *p, int n)
{
    int k = SSL_read(t->ssl, p, n);
    if (k > 0) return k;
    int e = SSL_get_error(t->ssl, k);
    ERR_clear_error();
    return e == SSL_ERROR_ZERO_RETURN ? 0 : -1;
}

void tls_close(tls *t)
{
    if (!t) return;
    if (SSL_shutdown(t->ssl) == 0) {                                /* close_notify sent: read to the server's own */
        char junk[512];
        for (int i = 0; i < 64 && SSL_read(t->ssl, junk, sizeof junk) > 0; i++) ;
    }
    if (t->parent) {                                                /* the tickets read on the way: for the next data connection */
        SSL_SESSION *se = SSL_get1_session(t->ssl);
        if (se && SSL_SESSION_is_resumable(se)) {
            if (t->parent->next) SSL_SESSION_free(t->parent->next);
            t->parent->next = se;
        } else if (se) SSL_SESSION_free(se);
    }
    ERR_clear_error();
    if (t->next) SSL_SESSION_free(t->next);
    SSL_free(t->ssl);
    free(t);
}

const char *tls_version(tls *t) { return t ? t->ver : ""; }

#else
/* ------------------------------------------------------------ SChannel */
#define SECURITY_WIN32
#include <winsock2.h>
#include <windows.h>
#include <security.h>
#include <schannel.h>
#include <wincrypt.h>

#define TLSBUF 65536

struct tls {
    SOCKET s;
    CredHandle *cred;
    CtxtHandle ctx; int have_ctx;
    DWORD flags;
    SecPkgContext_StreamSizes sz;
    char host[256];
    char *in; int inlen;                 /* received, not decrypted yet */
    char *plain; int plen, ppos;         /* decrypted, not given out yet */
    char *out;                           /* one encrypted record */
    int closed;
    char ver[16];
};

/* one credential for every connection: SChannel resumes sessions by credential +
   server name, so the FTPS data connections continue the control connection's
   session by themselves. The certificate is checked here after the handshake
   (verify_cert), the same way on every Windows version and under Wine. */
static CredHandle cred;
static int have_cred;

static CredHandle *get_cred(void)
{
    if (have_cred) return &cred;
    SCHANNEL_CRED sc; memset(&sc, 0, sizeof sc);
    sc.dwVersion = SCHANNEL_CRED_VERSION;
    sc.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION;
    TimeStamp ts;
    if (AcquireCredentialsHandleA(NULL, (LPSTR)UNISP_NAME_A, SECPKG_CRED_OUTBOUND, NULL, &sc, NULL, NULL, &cred, &ts) != SEC_E_OK) return NULL;
    have_cred = 1;
    return &cred;
}

/* the server's certificate: a chain to a root Windows trusts, valid now, for this name */
static int verify_cert(tls *t, char *err, size_t n)
{
    PCCERT_CONTEXT cert = NULL;
    if (QueryContextAttributesA(&t->ctx, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &cert) != SEC_E_OK || !cert) {
        snprintf(err, n, "certificate check failed: the server sent none");
        return -1;
    }
    CERT_CHAIN_PARA cp; memset(&cp, 0, sizeof cp);
    cp.cbSize = sizeof cp;
    LPSTR usage[1] = { (LPSTR)szOID_PKIX_KP_SERVER_AUTH };
    cp.RequestedUsage.dwType = USAGE_MATCH_TYPE_OR;
    cp.RequestedUsage.Usage.cUsageIdentifier = 1;
    cp.RequestedUsage.Usage.rgpszUsageIdentifier = usage;
    PCCERT_CHAIN_CONTEXT chain = NULL;
    DWORD e = 0;
    if (!CertGetCertificateChain(NULL, cert, NULL, cert->hCertStore, &cp, 0, NULL, &chain)) e = GetLastError() ? GetLastError() : 1;
    else {
        wchar_t wh[256];
        if (!MultiByteToWideChar(CP_UTF8, 0, t->host, -1, wh, 256)) wh[0] = 0;
        SSL_EXTRA_CERT_CHAIN_POLICY_PARA ex; memset(&ex, 0, sizeof ex);
        ex.cbStruct = sizeof ex;
        ex.dwAuthType = AUTHTYPE_SERVER;
        ex.pwszServerName = wh;
        CERT_CHAIN_POLICY_PARA pp; memset(&pp, 0, sizeof pp);
        pp.cbSize = sizeof pp; pp.pvExtraPolicyPara = &ex;
        CERT_CHAIN_POLICY_STATUS ps; memset(&ps, 0, sizeof ps);
        ps.cbSize = sizeof ps;
        if (!CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &pp, &ps)) e = GetLastError() ? GetLastError() : 1;
        else e = ps.dwError;
        CertFreeCertificateChain(chain);
    }
    CertFreeCertificateContext(cert);
    if (!e) return 0;
    switch ((unsigned long)e) {
    case 0x800B0109UL: snprintf(err, n, "certificate check failed: not trusted (self-signed or unknown issuer)"); break;
    case 0x800B010FUL: snprintf(err, n, "certificate check failed: it is for another server name"); break;
    case 0x800B0101UL: snprintf(err, n, "certificate check failed: expired or not yet valid"); break;
    case 0x800B010AUL: snprintf(err, n, "certificate check failed: incomplete chain"); break;
    case 0x800B0110UL: snprintf(err, n, "certificate check failed: not for a server"); break;
    default: snprintf(err, n, "certificate check failed (0x%08lx)", (unsigned long)e); break;
    }
    return -1;
}

static int raw_send(SOCKET s, const char *p, int n)
{
    while (n > 0) {
        int k = send(s, p, n, 0);
        if (k <= 0) return -1;
        p += k; n -= k;
    }
    return 0;
}

static void sec_error(SECURITY_STATUS ss, char *err, size_t n)
{
    switch ((unsigned long)ss) {
    case 0x80090325UL: snprintf(err, n, "certificate check failed: not trusted (self-signed or unknown issuer)"); break;
    case 0x80090322UL: snprintf(err, n, "certificate check failed: it is for another server name"); break;
    case 0x80090328UL: snprintf(err, n, "certificate check failed: expired"); break;
    case 0x80090327UL: snprintf(err, n, "certificate check failed: unknown problem"); break;
    case 0x80090331UL: snprintf(err, n, "TLS handshake failed: no common TLS version or cipher"); break;
    default: snprintf(err, n, "TLS handshake failed (0x%08lx)", (unsigned long)ss); break;
    }
}

/* the handshake from the current input on (also for a renegotiation); 0 ok */
static int hs_loop(tls *t, int need_more, char *err, size_t n)
{
    for (;;) {
        if (need_more || t->inlen == 0) {
            if (t->inlen >= TLSBUF) { snprintf(err, n, "TLS handshake failed (too long)"); return -1; }
            int k = recv(t->s, t->in + t->inlen, TLSBUF - t->inlen, 0);
            if (k <= 0) { snprintf(err, n, "TLS handshake failed (connection closed or timed out)"); return -1; }
            t->inlen += k;
        }
        need_more = 0;
        SecBuffer ib[2] = { { (unsigned long)t->inlen, SECBUFFER_TOKEN, t->in }, { 0, SECBUFFER_EMPTY, NULL } };
        SecBufferDesc id = { SECBUFFER_VERSION, 2, ib };
        SecBuffer ob[1] = { { 0, SECBUFFER_TOKEN, NULL } };
        SecBufferDesc od = { SECBUFFER_VERSION, 1, ob };
        DWORD outf = 0;
        SECURITY_STATUS ss = InitializeSecurityContextA(t->cred, &t->ctx, t->host, t->flags, 0, 0, &id, 0, NULL, &od, &outf, NULL);
        if (ss == SEC_E_INCOMPLETE_MESSAGE) { need_more = 1; continue; }
        if (ob[0].cbBuffer && ob[0].pvBuffer) {                     /* the next handshake message, or an alert */
            int bad = raw_send(t->s, ob[0].pvBuffer, (int)ob[0].cbBuffer);
            FreeContextBuffer(ob[0].pvBuffer);
            if (bad && (ss == SEC_E_OK || ss == SEC_I_CONTINUE_NEEDED)) { snprintf(err, n, "TLS handshake failed (connection lost)"); return -1; }
        }
        if (ss == SEC_E_OK || ss == SEC_I_CONTINUE_NEEDED) {
            if (ib[1].BufferType == SECBUFFER_EXTRA && ib[1].cbBuffer > 0) {
                memmove(t->in, t->in + t->inlen - (int)ib[1].cbBuffer, ib[1].cbBuffer);
                t->inlen = (int)ib[1].cbBuffer;
            } else t->inlen = 0;
            if (ss == SEC_E_OK) return 0;
            continue;
        }
        if (ss == SEC_I_INCOMPLETE_CREDENTIALS) continue;           /* asks for a client certificate: go on without */
        sec_error(ss, err, n);
        return -1;
    }
}

tls *tls_open(intptr_t s, const char *host, int verify, tls *reuse, char *err, size_t n)
{
    (void)reuse;                                                    /* SChannel's own session cache does it */
    CredHandle *cred = get_cred();
    if (!cred) { snprintf(err, n, "TLS is not available (SChannel)"); return NULL; }
    tls *t = calloc(1, sizeof *t);
    if (!t) { snprintf(err, n, "TLS: out of memory"); return NULL; }
    t->s = (SOCKET)s; t->cred = cred;
    t->in = malloc(TLSBUF); t->plain = malloc(TLSBUF);
    if (!t->in || !t->plain) { free(t->in); free(t->plain); free(t); snprintf(err, n, "TLS: out of memory"); return NULL; }
    snprintf(t->host, sizeof t->host, "%s", host);
    t->flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
               ISC_REQ_EXTENDED_ERROR | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM | ISC_REQ_MANUAL_CRED_VALIDATION;
    SecBuffer ob[1] = { { 0, SECBUFFER_TOKEN, NULL } };
    SecBufferDesc od = { SECBUFFER_VERSION, 1, ob };
    DWORD outf = 0;
    SECURITY_STATUS ss = InitializeSecurityContextA(cred, NULL, t->host, t->flags, 0, 0, NULL, 0, &t->ctx, &od, &outf, NULL);
    if (ss != SEC_I_CONTINUE_NEEDED) { sec_error(ss, err, n); goto fail; }
    t->have_ctx = 1;
    int bad = ob[0].pvBuffer ? raw_send(t->s, ob[0].pvBuffer, (int)ob[0].cbBuffer) : -1;
    if (ob[0].pvBuffer) FreeContextBuffer(ob[0].pvBuffer);
    if (bad) { snprintf(err, n, "TLS handshake failed (connection lost)"); goto fail; }
    if (hs_loop(t, 1, err, n) != 0) goto fail;
    if (verify && verify_cert(t, err, n) != 0) goto fail;
    if (QueryContextAttributesA(&t->ctx, SECPKG_ATTR_STREAM_SIZES, &t->sz) != SEC_E_OK) { snprintf(err, n, "TLS: no stream sizes"); goto fail; }
    if (t->sz.cbMaximumMessage > 16384) t->sz.cbMaximumMessage = 16384;
    t->out = malloc(t->sz.cbHeader + t->sz.cbMaximumMessage + t->sz.cbTrailer);
    if (!t->out) { snprintf(err, n, "TLS: out of memory"); goto fail; }
    SecPkgContext_ConnectionInfo ci;
    snprintf(t->ver, sizeof t->ver, "TLS");
    if (QueryContextAttributesA(&t->ctx, SECPKG_ATTR_CONNECTION_INFO, &ci) == SEC_E_OK) {
        DWORD p = ci.dwProtocol;
        if (p & 0x00002000) snprintf(t->ver, sizeof t->ver, "TLS 1.3");        /* SP_PROT_TLS1_3_CLIENT */
        else if (p & SP_PROT_TLS1_2_CLIENT) snprintf(t->ver, sizeof t->ver, "TLS 1.2");
        else if (p & SP_PROT_TLS1_1_CLIENT) snprintf(t->ver, sizeof t->ver, "TLS 1.1");
        else if (p & SP_PROT_TLS1_0_CLIENT) snprintf(t->ver, sizeof t->ver, "TLS 1.0");
    }
    return t;
fail:
    if (t->have_ctx) DeleteSecurityContext(&t->ctx);
    free(t->in); free(t->plain); free(t->out); free(t);
    return NULL;
}

int tls_send(tls *t, const void *p, int n)
{
    const char *src = p;
    int done = 0;
    while (done < n) {
        int k = n - done;
        if (k > (int)t->sz.cbMaximumMessage) k = (int)t->sz.cbMaximumMessage;
        memcpy(t->out + t->sz.cbHeader, src + done, (size_t)k);
        SecBuffer b[4] = {
            { t->sz.cbHeader, SECBUFFER_STREAM_HEADER, t->out },
            { (unsigned long)k, SECBUFFER_DATA, t->out + t->sz.cbHeader },
            { t->sz.cbTrailer, SECBUFFER_STREAM_TRAILER, t->out + t->sz.cbHeader + k },
            { 0, SECBUFFER_EMPTY, NULL } };
        SecBufferDesc d = { SECBUFFER_VERSION, 4, b };
        if (EncryptMessage(&t->ctx, 0, &d, 0) != SEC_E_OK) return -1;
        if (raw_send(t->s, t->out, (int)(b[0].cbBuffer + b[1].cbBuffer + b[2].cbBuffer)) != 0) return -1;
        done += k;
    }
    return done;
}

int tls_recv(tls *t, void *p, int n)
{
    for (;;) {
        if (t->ppos < t->plen) {
            int k = t->plen - t->ppos; if (k > n) k = n;
            memcpy(p, t->plain + t->ppos, (size_t)k);
            t->ppos += k;
            return k;
        }
        if (t->closed) return 0;
        if (t->inlen > 0) {
            SecBuffer b[4] = { { (unsigned long)t->inlen, SECBUFFER_DATA, t->in },
                               { 0, SECBUFFER_EMPTY, NULL }, { 0, SECBUFFER_EMPTY, NULL }, { 0, SECBUFFER_EMPTY, NULL } };
            SecBufferDesc d = { SECBUFFER_VERSION, 4, b };
            SECURITY_STATUS ss = DecryptMessage(&t->ctx, &d, 0, NULL);
            if (ss == SEC_E_OK || ss == SEC_I_RENEGOTIATE || ss == SEC_I_CONTEXT_EXPIRED) {
                char *extra = NULL; int exn = 0;
                t->plen = t->ppos = 0;
                for (int i = 1; i < 4; i++) {
                    if (b[i].BufferType == SECBUFFER_DATA && b[i].cbBuffer > 0 && b[i].cbBuffer <= TLSBUF) {
                        memcpy(t->plain, b[i].pvBuffer, b[i].cbBuffer);
                        t->plen = (int)b[i].cbBuffer;
                    } else if (b[i].BufferType == SECBUFFER_EXTRA && b[i].cbBuffer > 0) {
                        extra = b[i].pvBuffer; exn = (int)b[i].cbBuffer;
                    }
                }
                if (extra) memmove(t->in, extra, (size_t)exn);
                t->inlen = exn;
                if (ss == SEC_I_CONTEXT_EXPIRED) t->closed = 1;     /* close_notify */
                if (ss == SEC_I_RENEGOTIATE) {                      /* a handshake message (e.g. TLS 1.3 session ticket) */
                    char e[120];
                    if (hs_loop(t, 0, e, sizeof e) != 0) return -1;
                }
                continue;
            }
            if (ss != SEC_E_INCOMPLETE_MESSAGE) return -1;
        }
        if (t->inlen >= TLSBUF) return -1;
        int k = recv(t->s, t->in + t->inlen, TLSBUF - t->inlen, 0);
        if (k == 0) return 0;
        if (k < 0) return -1;
        t->inlen += k;
    }
}

void tls_close(tls *t)
{
    if (!t) return;
    if (t->have_ctx) {
        DWORD type = SCHANNEL_SHUTDOWN;
        SecBuffer cb[1] = { { sizeof type, SECBUFFER_TOKEN, &type } };
        SecBufferDesc cd = { SECBUFFER_VERSION, 1, cb };
        if (ApplyControlToken(&t->ctx, &cd) == SEC_E_OK) {
            SecBuffer ob[1] = { { 0, SECBUFFER_TOKEN, NULL } };
            SecBufferDesc od = { SECBUFFER_VERSION, 1, ob };
            DWORD outf = 0;
            SECURITY_STATUS ss = InitializeSecurityContextA(t->cred, &t->ctx, t->host, t->flags, 0, 0, NULL, 0, NULL, &od, &outf, NULL);
            if ((ss == SEC_E_OK || ss == SEC_I_CONTEXT_EXPIRED) && ob[0].pvBuffer && ob[0].cbBuffer)
                raw_send(t->s, ob[0].pvBuffer, (int)ob[0].cbBuffer);
            if (ob[0].pvBuffer) FreeContextBuffer(ob[0].pvBuffer);
        }
        DeleteSecurityContext(&t->ctx);
    }
    free(t->in); free(t->plain); free(t->out); free(t);
}

const char *tls_version(tls *t) { return t ? t->ver : ""; }
#endif
