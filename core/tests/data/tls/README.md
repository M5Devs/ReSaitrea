# Test-only TLS material

`test-cert.pem` / `test-key.pem` are a self-signed certificate and its key,
generated for the loopback `wss://` tests (`/CN=localhost`, SAN
`DNS:localhost, IP:127.0.0.1`, valid until 2036).

They are **not** a secret and **not** used by any shipped component: the
private key only exists so the test process can terminate TLS on 127.0.0.1 for
the duration of a test. Never reuse them for a real listener.

Regenerate with:

    openssl req -x509 -newkey rsa:2048 -nodes \
        -keyout test-key.pem -out test-cert.pem -days 3650 \
        -subj "/CN=localhost" -addext "subjectAltName=DNS:localhost,IP:127.0.0.1"
