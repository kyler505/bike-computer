FROM python:3.12-slim

ENV PYTHONDONTWRITEBYTECODE=1 \
    PYTHONUNBUFFERED=1 \
    KYCYCLE_RELAY_STATE_DIR=/data \
    KYCYCLE_RELAY_HOST=0.0.0.0 \
    KYCYCLE_RELAY_PORT=8787 \
    KYCYCLE_RELAY_SYNC_INTERVAL=5

WORKDIR /app

COPY kycycle_relay ./kycycle_relay

RUN useradd --create-home --uid 10001 kycycle \
    && mkdir -p /data \
    && chown -R kycycle:kycycle /data

USER kycycle
VOLUME ["/data"]
EXPOSE 8787

HEALTHCHECK --interval=30s --timeout=3s --start-period=5s --retries=3 \
    CMD python -c "import urllib.request; urllib.request.urlopen('http://127.0.0.1:8787/healthz', timeout=2)"

CMD ["python", "-m", "kycycle_relay", "serve"]
