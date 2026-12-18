FROM python:3.13-slim

ENV PYTHONDONTWRITEBYTECODE=1 \
    PYTHONUNBUFFERED=1 \
    PYTHONPATH=/app/esp32_direct/tools:/app/tools

RUN useradd --create-home --uid 10001 csergy
WORKDIR /app

COPY esp32_direct/deploy/factory-web/requirements.txt /tmp/requirements.txt
RUN pip install --no-cache-dir --requirement /tmp/requirements.txt \
    && rm /tmp/requirements.txt

COPY tools/sn_encoder.py /app/tools/sn_encoder.py
COPY esp32_direct/tools /app/esp32_direct/tools
COPY esp32_direct/deploy/factory-web/bundled-firmware /app/esp32_direct/release/firmware/modbus-panel
COPY esp32_direct/deploy/factory-web/bundled-firmware-current /app/esp32_direct/release/firmware/modbus-panel-current

RUN mkdir -p /app/esp32_direct/release /data \
    && chown -R csergy:csergy /app /data

USER csergy
EXPOSE 8765
VOLUME ["/data"]
HEALTHCHECK --interval=30s --timeout=3s --start-period=10s --retries=3 \
  CMD python -c "import urllib.request; assert urllib.request.urlopen('http://127.0.0.1:8765/factory/healthz', timeout=2).read() == b'CSERGY Factory Web 3.1.2'"

ENTRYPOINT ["python", "-X", "utf8", "/app/esp32_direct/tools/factory_web.py"]
CMD ["--host", "0.0.0.0", "--port", "8765", "--data-dir", "/data", "--base-path", "/factory", "--no-browser"]
