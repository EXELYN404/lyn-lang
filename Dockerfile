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
RUN apk add --no-cache gcc musl-dev binutils libgcc git curl-dev openssl-dev zlib-dev z3
COPY --from=build /src/lyn /usr/local/bin/lyn
COPY --from=build /src/runtime /usr/local/share/lyn/runtime
COPY --from=build /src/std /usr/local/share/lyn/std
COPY --from=build /src/SPEC.md /usr/local/share/lyn/SPEC.md
ENV LYN_HOME=/usr/local/share/lyn
RUN lyn doctor
WORKDIR /workspace
CMD ["lyn", "doctor"]
