FROM alpine:3.22 AS build
RUN apk add --no-cache build-base openssl-dev openssl-libs-static
WORKDIR /src
COPY src/server.c src/diagnostics.h src/protocol.h src/web.h src/registration.c src/registration.h ./
RUN cc -std=c11 -O2 -Wall -Wextra -Werror -static -s server.c registration.c -pthread -lcrypto -o /server \
    && mkdir -m 700 /data && chown 65534:65534 /data

FROM scratch
COPY --from=build /server /server
COPY --from=build --chown=65534:65534 /data /data
ENV PRIBLIZIT_REGISTRATIONS=/data/registrations.dat
COPY dist/Priblizit.exe /Priblizit.exe
COPY dist/PriblizitSetup.exe /PriblizitSetup.exe
USER 65534:65534
EXPOSE 8080 43879/udp
ENTRYPOINT ["/server","8080","--proxy"]
