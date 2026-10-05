# Hermes charm bridge (FastAPI). Mount your agents.yaml + env at runtime.
FROM python:3.12-slim

WORKDIR /app
COPY requirements.txt .
RUN pip install --no-cache-dir -r requirements.txt
COPY charm_bridge ./charm_bridge
COPY agents.yaml agents.mock.yaml ./

ENV CHARM_BIND=0.0.0.0 \
    CHARM_PORT=8443 \
    CHARM_REGISTRY=/config/agents.yaml \
    CHARM_DB_PATH=/data/inbox.sqlite3 \
    CHARM_ALLOW_PLAIN_HTTP=1

EXPOSE 8443
VOLUME ["/config", "/data"]
CMD ["python", "-m", "charm_bridge"]
