#pragma once

#include "Strata/Renderer/TransientLights.h"

#include <string>
#include <utility>

namespace Strata::Tests
{

	// A transient light source registered for a test's scope (TransientLightRegistry is process-wide): it is unregistered when
	// the scope ends, also when a failed REQUIRE leaves it by an exception, so that no later test calls a source whose
	// captured locals are gone.
	class ScopedTransientLightSource
	{
	public:
		ScopedTransientLightSource(std::string name, TransientLightSource source)
			: m_Name(std::move(name))
		{
			m_Registered = TransientLightRegistry::Register(m_Name, std::move(source));
		}
		~ScopedTransientLightSource()
		{
			if (m_Registered)
				TransientLightRegistry::Unregister(m_Name);
		}
		ScopedTransientLightSource(const ScopedTransientLightSource&) = delete;
		ScopedTransientLightSource& operator=(const ScopedTransientLightSource&) = delete;

		bool IsRegistered() const { return m_Registered; }
	private:
		std::string m_Name;
		bool m_Registered = false;
	};

}
