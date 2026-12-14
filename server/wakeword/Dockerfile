FROM python:3.11-slim

RUN pip install --no-cache-dir "openwakeword==0.6.0" onnxruntime "paho-mqtt>=2.0" numpy \
 && python -c "import openwakeword.utils as u; u.download_models(['hey_jarvis'])"

WORKDIR /app
COPY wake_server.py .
# put your trained hey_buddy.onnx in ./models (mounted at /models)
CMD ["python", "-u", "wake_server.py"]
