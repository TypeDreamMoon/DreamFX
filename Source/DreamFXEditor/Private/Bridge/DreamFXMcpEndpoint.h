#pragma once

namespace UE::DreamFX::Editor
{
	/** Optional, authenticated, loopback-only DreamMCP protocol 1 endpoint. */
	class FDreamFXMcpEndpoint
	{
	public:
		static void Register();
		static void Unregister();
	};
}
