import time
from contextlib import asynccontextmanager
from pathlib import Path

from fastapi import FastAPI, Request
from fastapi.staticfiles import StaticFiles

from . import db
from .alerts import router as alerts_router
from .api import router
from .calibration import router as calibration_router
from .certs_endpoint import router as certs_router
from .commands import router as commands_router
from .config import settings
from .coverage import router as coverage_router
from .dashboard import router as dashboard_router
from .evaluation import router as evaluation_router
from .fleet import router as fleet_router
from .legal import router as legal_router
from .live import router as live_router
from .retention import RetentionScheduler
from .tokens import router as tokens_router

_STARTED_MONO = time.monotonic()


@asynccontextmanager
async def lifespan(app: FastAPI):
    db.engine()
    scheduler = RetentionScheduler()
    scheduler.start()
    print("cauce-central listo | db:", settings.db_path, flush=True)
    try:
        yield
    finally:
        scheduler.stop()


app = FastAPI(
    title="CAUCE Central",
    version="0.1.0",
    description="Multi-node backend for CAUCE microstations",
    lifespan=lifespan,
)


@app.middleware("http")
async def basic_credentials_as_bearer(request: Request, call_next):
    # Rewritten before routing so every gate sees one credential shape; see
    # security.basic_to_bearer for why unsafe methods need X-Requested-With.
    from .security import basic_to_bearer

    bearer = basic_to_bearer(request.headers.get("authorization"), request.method,
                             request.headers.get("x-requested-with"))
    if bearer is not None:
        headers = [(k, v) for k, v in request.scope["headers"] if k != b"authorization"]
        headers.append((b"authorization", bearer.encode("latin-1")))
        request.scope["headers"] = headers
    return await call_next(request)


@app.get("/healthz")
def healthz() -> dict:
    from .db import engine, query
    nodes = query("SELECT COUNT(*) AS c FROM nodes")
    measurements = query("SELECT COUNT(*) AS c FROM measurements")
    tables = {}
    for name in ("sites", "interventions", "sync_batches", "alert_rules",
                 "alert_log", "commands", "calibration",
                 "maintenance_events", "agg_15min", "agg_hourly",
                 "agg_daily", "api_tokens"):
        try:
            tables[name] = query(f"SELECT COUNT(*) AS c FROM {name}")[0]["c"]
        except Exception:
            tables[name] = None
    try:
        db_bytes = engine().execute(
            "SELECT page_count * page_size FROM pragma_page_count(),"
            " pragma_page_size()").fetchone()[0]
    except Exception:
        db_bytes = None
    return {"status": "ok", "service": "cauce-central",
            "version": app.version,
            "uptime_s": int(time.monotonic() - _STARTED_MONO),
            "nodes": nodes[0]["c"] if nodes else 0,
            "measurements": measurements[0]["c"] if measurements else 0,
            "tables": tables,
            "db_size_bytes": db_bytes,
            "rate_limit_per_minute": settings.rate_limit_per_minute}


@app.middleware("http")
async def harden_api_responses(request: Request, call_next):
    """Stops a browser from sniffing a JSON response as HTML.

    The dashboard escapes everything it renders, but the JSON API echoes stored
    identifiers verbatim, and `json.dumps` does not escape `<`, `>` or `&`. Served
    as `application/json` that is inert; served, sniffed or mis-typed it is not.
    Declaring the type removes the guesswork. The dashboard pages keep their own
    CSP-friendly headers.
    """
    response = await call_next(request)
    content_type = response.headers.get("content-type", "")
    if "text/html" not in content_type:
        response.headers["X-Content-Type-Options"] = "nosniff"
    return response


# The Meowpany kit (fonts, tokens, footer, logos): served by the central itself, so the dashboard
# looks the same with no internet. Public on purpose: it holds nothing but the studio's look.
app.mount("/brand", StaticFiles(directory=Path(__file__).parent / "brand"), name="brand")
app.include_router(router)
app.include_router(alerts_router)
app.include_router(evaluation_router)
app.include_router(dashboard_router)
app.include_router(legal_router)
app.include_router(live_router)
app.include_router(coverage_router)
app.include_router(fleet_router)
app.include_router(calibration_router)
app.include_router(commands_router)
app.include_router(tokens_router)
# Certificates. Separate module because the trust story differs: these are gated by a CA
# signature, not by the shared admin token. See `certs_endpoint`'s module docstring.
app.include_router(certs_router)
