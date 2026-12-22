FROM python:3.12-slim
RUN apt-get update -qq && apt-get install -qqy --no-install-recommends dosfstools e2fsprogs fdisk exfatprogs dmsetup > /dev/null && rm -rf /var/lib/apt/lists/*
