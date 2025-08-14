ARG PUSHGATEWAY_VERSION=v1.10.0

FROM quay.io/prometheus/pushgateway:${PUSHGATEWAY_VERSION} AS pushgateway

FROM debian:bullseye-slim

RUN apt-get update -qq && \
    apt-get install --yes --no-install-recommends ca-certificates curl jq && \
    apt-get clean && \
    rm -rf /var/lib/apt/lists/*

COPY --chown=nobody:nobody --chmod=755 stale-metrics-cleaner.sh /usr/local/bin/stale-metrics-cleaner

COPY --from=pushgateway /bin/pushgateway /usr/local/bin/pushgateway

EXPOSE 9091

USER 65534

ENTRYPOINT ["/usr/local/bin/pushgateway"]
