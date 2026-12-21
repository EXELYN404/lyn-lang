# Ultra-lightweight Lyn sandbox: gcc + the Lyn compiler, ready for AI agents.
FROM alpine:3.20 AS build
RUN apk add --no-cache build-base python3 git
WORKDIR /src
COPY Makefile ./
COPY compiler ./compiler
COPY runtime ./runtime
COPY scripts ./scripts
COPY std ./std
COPY SPEC.md ./
RUN make -j"$(nproc)" && strip lyn

FROM alpine:3.20
LABEL org.opencontainers.image.title="lyn-sandbox" \
      org.opencontainers.image.version="1.3.0" \
      org.opencontainers.image.source="https://github.com/Exelyn-Research/lyn-lang"
RUN apk add --no-cache gcc musl-dev binutils libgcc make git curl-dev openssl-dev zlib-dev z3
COPY --from=build /src/lyn /usr/local/bin/lyn
COPY --from=build /src/runtime /usr/local/share/lyn/runtime
COPY --from=build /src/std /usr/local/share/lyn/std
COPY --from=build /src/SPEC.md /usr/local/share/lyn/SPEC.md
ENV LYN_HOME=/usr/local/share/lyn
RUN lyn doctor
HEALTHCHECK --interval=30s --timeout=5s CMD lyn doctor >/dev/null || exit 1
WORKDIR /workspace
CMD ["sh"]
