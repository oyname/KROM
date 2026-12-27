"""Web rendering may depend on the backend, never the other way round."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]


def sources(folder):
    for path in (ROOT / folder).rglob("*"):
        if path.suffix in {".hpp", ".cpp", ".h"}:
            yield path, path.read_text(encoding="utf-8")


class WebArchitecture(unittest.TestCase):
    def test_core_boundary(self):
        for folder in ("include", "src/renderer", "src/rendergraph"):
            for path, code in sources(folder):
                self.assertNotRegex(code, r'#\s*include\s*[<"][^">]*(webgpu|web_renderer)/', path)
                if "rendergraph" in path.parts:
                    self.assertNotRegex(code.lower(), r'webgpu|wgpu::|web_renderer', path)

    def test_backend_boundary(self):
        for path, code in sources("addons/webgpu"):
            self.assertNotRegex(code, r'ecs::|#\s*include\s*["<](ecs/|addons/web_renderer/)', path)

    def test_registration(self):
        manager = (ROOT / "src/app/KromSceneManager.cpp").read_text()
        wrapper = (ROOT / "src/app/KromWrapper.cpp").read_text()
        scene = (ROOT / "addons/web_renderer/Scene.cpp").read_text()
        self.assertNotRegex(manager, r'kromgpu::|addons/web(gpu|_renderer)/')
        self.assertNotIn("DrawScene(", wrapper)
        self.assertIn(".RenderFrame(", wrapper)
        self.assertIn("RegisterRenderPipeline(", scene)
        self.assertIn("RegisterSceneExtractionStep(", scene)
        self.assertNotRegex(scene, r'->Submit\(|\.Compile\(')
        quality = (ROOT / "addons/web_renderer/Quality.cpp").read_text()
        self.assertIn(".ImportHistoryPair(", quality)
        self.assertIn(".CreateTransientRenderTarget(", quality)
        self.assertNotIn(".Submit(", quality.split("void Build(RenderGraph &graph")[-1])


if __name__ == "__main__":
    unittest.main()
