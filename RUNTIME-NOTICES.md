# Runtime redistribution notes

The Linux executables were built with GCC 14.2.0 on Debian, with `-static`.
The Windows executables were developer-built with MinGW; their exact compiler
and runtime versions have not been supplied. The current Debian reference
notices for glibc and GCC are included as reference material, not proof of the
exact runtime versions linked into these frozen binaries. GNU runtime libraries
retain their own terms (including applicable exceptions). The project MIT
licence does not replace those terms.

Before public release, confirm the exact runtime packages and applicable
redistribution requirements, including corresponding library source and
relinking provisions for statically linked LGPL components where applicable.
The four application build inputs and build instructions are supplied separately
in the source asset. This alone does not establish complete runtime compliance.
Do not treat these notices as a legal clearance or a source offer.
