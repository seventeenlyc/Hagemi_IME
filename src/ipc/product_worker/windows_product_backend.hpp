#pragma once
#ifdef _WIN32
#include "windows_product_launcher.hpp"
#include "product_worker_backend_owner.hpp"

namespace hagemi::ipc::product_worker {
// The production owner has one fixed protected connection implementation;
// the portable core is also exercised with a deterministic test transport.
using ProductWorkerBackend = ProductWorkerBackendOwner<ProductWorkerConnection>;
} // namespace hagemi::ipc::product_worker
#endif
