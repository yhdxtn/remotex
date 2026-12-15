FROM golang:1.26.12-alpine AS build
WORKDIR /src
COPY go.mod go.sum ./
RUN go mod download
COPY . .
RUN CGO_ENABLED=0 go build -trimpath -ldflags="-s -w" -o /out/remotex .
FROM alpine:3.24
RUN adduser -D -H -u 10001 remotex
COPY --from=build /out/remotex /usr/local/bin/remotex
USER remotex
ENTRYPOINT ["/usr/local/bin/remotex"]


