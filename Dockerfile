FROM alpine:3.22 AS build
RUN apk add --no-cache build-base openssl-dev openssl-libs-static
WORKDIR /src
COPY src/server.c src/protocol.h src/web.h ./
RUN cc -std=c11 -O2 -Wall -Wextra -Werror -static -s server.c -lcrypto -o /server

FROM scratch
COPY --from=build /server /server
COPY dist/Priblizit.exe /Priblizit.exe
COPY dist/PriblizitSetup.exe /PriblizitSetup.exe
USER 65534:65534
EXPOSE 8080
ENTRYPOINT ["/server","8080","--proxy"]
