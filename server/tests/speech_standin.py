"""Stand-in for the Speaches container, for testing the stack on a Mac without Docker.

It serves the same two OpenAI-style endpoints the n8n workflows call:

  POST /v1/audio/transcriptions   multipart: file, model, language, response_format  -> {"text": "..."}
  POST /v1/audio/speech           JSON: model, voice, input, response_format="wav"   -> audio/wav

Speech-to-text is the real faster-whisper model (the one Speaches runs).
Text-to-speech uses the Mac's own `say` voice instead of Kokoro.
Like Speaches (FastAPI), it answers 422 when a required field is missing or
the audio is not sent as a file upload.

    uvicorn speech_standin:app --host 127.0.0.1 --port 8000
"""
import os
import subprocess
import tempfile

from faster_whisper import WhisperModel
from starlette.applications import Starlette
from starlette.datastructures import UploadFile
from starlette.responses import JSONResponse, Response
from starlette.routing import Route

STT_MODEL = os.getenv("STT_MODEL", "Systran/faster-distil-whisper-small.en")
VOICE = os.getenv("SAY_VOICE", "Samantha")
_model = None


def model() -> WhisperModel:
    global _model
    if _model is None:
        _model = WhisperModel(STT_MODEL, device="cpu", compute_type="int8")
    return _model


def bad(msg: str) -> JSONResponse:
    print(f"[422] {msg}", flush=True)
    return JSONResponse({"detail": msg}, status_code=422)


async def transcriptions(request):
    form = await request.form()
    upload = form.get("file")
    if not isinstance(upload, UploadFile) or not upload.filename:
        return bad("field 'file' must be a file upload with a filename")
    if not form.get("model"):
        return bad("field 'model' is required")
    data = await upload.read()
    with tempfile.NamedTemporaryFile(suffix=".wav") as tmp:
        tmp.write(data)
        tmp.flush()
        segments, _ = model().transcribe(tmp.name, language=form.get("language") or None)
        text = " ".join(s.text.strip() for s in segments).strip()
    print(f"[stt] {len(data)} bytes, filename={upload.filename!r}, type={upload.content_type!r}, "
          f"model={form.get('model')!r} -> {text!r}", flush=True)
    return JSONResponse({"text": text})


async def speech(request):
    body = await request.json()
    for key in ("model", "voice", "input"):
        if not body.get(key):
            return bad(f"field '{key}' is required")
    if body.get("response_format", "mp3") != "wav":
        return bad("this stand-in only makes wav")
    with tempfile.TemporaryDirectory() as d:
        aiff, wav = os.path.join(d, "a.aiff"), os.path.join(d, "a.wav")
        subprocess.run(["say", "-v", VOICE, "-o", aiff, str(body["input"])], check=True)
        subprocess.run(["afconvert", "-f", "WAVE", "-d", "LEI16@24000", "-c", "1", aiff, wav], check=True)
        with open(wav, "rb") as f:
            audio = f.read()
    print(f"[tts] {len(audio)} bytes for {str(body['input'])[:70]!r}", flush=True)
    return Response(audio, media_type="audio/wav")


app = Starlette(routes=[
    Route("/v1/audio/transcriptions", transcriptions, methods=["POST"]),
    Route("/v1/audio/speech", speech, methods=["POST"]),
])
