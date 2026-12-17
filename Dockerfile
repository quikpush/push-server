FROM ubuntu:24.04

# Set the working directory
WORKDIR /bin

# Copy the pushserver binary to /bin in the Docker container
COPY bin/pushserver /bin/pushserver

# Make sure the /bin/pushserver is executable
RUN chmod +x /bin/pushserver

USER nobody

ENTRYPOINT ["/bin/pushserver"]
