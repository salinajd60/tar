FROM python:3.9-slim

WORKDIR /app

# Install dependencies
RUN pip install --no-cache-dir requests antithesis

# Copy the sentinel script
COPY sentinel.py /app/

# Make the script executable
RUN chmod +x /app/sentinel.py

# Set the entrypoint
ENTRYPOINT ["python", "/app/sentinel.py"]