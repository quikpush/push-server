FROM ubuntu:24.04

# Set the working directory
WORKDIR /bin

# Copy the pushserver binary to /bin in the Docker container
COPY bin/pushserver /bin/pushserver

# The server checks the TLS certificates of Google and of the auth service
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl && rm -rf /var/lib/apt/lists/*

# Make sure the /bin/pushserver is executable
RUN chmod +x /bin/pushserver

USER nobody

ENTRYPOINT ["/bin/pushserver"]
