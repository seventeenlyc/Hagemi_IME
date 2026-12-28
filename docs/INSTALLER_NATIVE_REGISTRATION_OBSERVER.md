# Native read-only registration observer

The registration helper now shares a registry-only observer in
`native/HagemiRegistrationObserver.hpp`. It reads the product COM class in
both explicit registry views, refuses user shadows, checks exact
InprocServer32 and Apartment registration, then reads all five allowed
Chinese TIP language/profile trees and the real Simplified Chinese TSF
profile. It does not require the expected generation directory to exist for
the completely absent state. This is registry evidence only, not proof of
file identity or authenticity; the session must independently authenticate
the active generation under its held lease before mapping it to a journal
image. A partial/foreign/unknown result must not authorize an effect.

The existing production `status` path retains its DLL preflight.
`observe-active`, `register-active` and `unregister-active` are compiled
only into the existing hosted registration fixture, accept no directory
argument, and use its fixed `active/` slot. They are rejected by the
production executable. Production mutation remains disabled.

Hosted native testing checks registry absence without an active directory,
flat-layout registrations classified foreign relative to the active slot,
unexpected TIP profile rejection, both explicit HKCU COM/TIP shadow views
with product-only sentinels, creation-disposition and exact typed-marker
cleanup checks, and refusal of fixture registration, actual paired registration of the
already-built fixture payload under the active slot, exact readback and
paired unregistration. The test uses a disposable hosted runner only;
no installer or real user files are involved. The observer is not yet
wired to the lease-bound install coordinator; no production registration,
end-to-end installation or real desktop usability claim is made.
