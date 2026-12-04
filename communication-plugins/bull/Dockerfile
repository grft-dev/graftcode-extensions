FROM redis:7-alpine

# Other containers reach Redis on the Docker bridge, which is not loopback.
# Protected mode would refuse those clients when no password is set.
CMD ["redis-server", "--protected-mode", "no"]

EXPOSE 6379
